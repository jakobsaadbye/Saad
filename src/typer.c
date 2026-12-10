#include <ctype.h>
#include "const_expr.c"
#include "index.h"
#include "lib/string_builder.h"
#include "ir.h"

#define DEBUG_THERE_WERE_ERRORS 0

// A method of a newtype that register_method_early() saw before the newtype was resolved. check_type_alias() registers it
typedef struct PendingNewtypeMethod {
    AstIdentifier  *newtype;
    AstFile        *file;
    AstDeclaration *decl;
} PendingNewtypeMethod;

typedef struct Typer {
    Parser *parser;
    ConstEvaluator *const_evaluator;

    AstFile  *current_file;
    AstBlock *current_scope;

    AstFunctionDefn *enclosing_function; // Used by return statements to know which function they belong to. Is always a pointer to the last element on the enclosing function stack
    EnclosingLoop   *enclosing_loop;     // Used by break or continue statements to know where to branch to

    DynamicArray     enclosing_function_stack;

    AstDeclaration  *inside_declaration;  // Set if we are currently type checking a declaration
    AstExtern       *inside_extern_block; // Set if we are currently type checking function definitions inside an extern block

    ////////////////////////////////////////////////////////////////////
    // Non state related fields
    ////////////////////////////////////////////////////////////////////
    TypeAny         *type_any;       // The resolved type of 'any'
    TypeString      *type_string;    // The resolved type of 'string'
    
    DynamicArray     struct_wait_list; // of *AstIdentifier. A list of struct identifiers that are waiting to be sized as they depend on knowing the size of other structs
    
    int next_unique_symbol_id;
    int array_literal_depth;

    int  generic_depth;               // How many generic function instances are currently being checked inside each other
    int  runtime_branch_depth;        // In a copy of a function with Code parameters: how many ifs, loops and switches that run in the program the check is in
    AstFunctionCall *code_call;       // The call whose copy of a function with Code parameters is checked, or NULL
    bool code_call_reported;          // Set when compiler.error of the copy reported its error, which needs no note of where it was put in
    Type *call_result_type;           // The type wanted of the result of the call that is checked, e.g of escape(x => x + n), or NULL
                 // tree_of makes the ast.Code of a lambda that is code, with the functions of std/prelude/ast.sd
    bool generic_depth_limit_reached; // Set when generic_depth hits GENERIC_DEPTH_LIMIT, so that the error is not followed by a note for every level
    bool checking_callee;             // Set while checking the function expression of a call. Generic functions may only be used as a callee
    bool type_name_as_base;           // Set while checking the left side of a member access, where a type name is the type, e.g Color.red, Point.origin()
    int  struct_check_depth;          // How many struct definitions are currently being checked inside each other
    bool indexing_unused_generics;    // Checking the generics that nothing instantiates, for the index. See index_unused_generics()

    TypeStruct *any_method_holder; // Holds the methods declared on any e.g 'toInt :: method (value: any) -> i64, bool'
    TypeStruct *primitive_method_holders[PRIMITIVE_COUNT]; // Holds the methods declared on each primitive type e.g 'hash :: method (x: int) -> u64'. See method_holder_of()

    bool checking_place; // Set before checking an expression that is used as a place e.g the left side of an assignment, so that xs[i] uses indexRef()
    bool current_place;  // The value of checking_place for the expression being checked right now
    int  next_hidden_local_id;

    bool checking_member_default; // Set while checking the members of a struct and their default values e.g 'age: int = 30;'
    bool wants_all_results;       // Set before checking a value whose results are all taken, e.g of 'a, err := f()'. Else an error result that isn't taken is thrown

    TypeStruct  *flags_method_holder; // The methods of every enum flags, those of 'extend enumflags F', e.g has
    TypeStruct  *slice_method_holder; // The methods of slices, e.g those of 'extend []T'. Fixed arrays and lists of [..]T have them too

    DynamicArray anonymous_types; // of *Type. One anonymous struct or enum for each set of members e.g struct { age: int; }, so that the same members are the same type

    DynamicArray function_locals;       // of *AstIdentifier. The variables declared in the functions being checked, see warn_unused_locals()
    DynamicArray pending_newtype_methods; // of PendingNewtypeMethod. Methods of newtypes that aren't resolved yet, see register_method_early()
    bool         plain_assignment_target; // Set while checking the place of 'x = value', which gives x a value without using it

    // Kind enums (docs/kind_enums.md)
    DynamicArray narrowings;       // of Narrowing. The variables narrowed by a check of their kind where the code is now
    bool         allow_enum_group; // Set while checking the value of 'x.kind == .expr' or a case: a group of a kind enum may be there
} Typer;

// x.kind == .struct: x is a *TypeStruct here, see push_narrowings
typedef struct EnclosingLoop EnclosingLoop;
typedef struct Narrowing {
    AstIdentifier *variable;
    Type          *type;        // The pointer to the subtype
    bool           ended;       // x was given another value after the check
    AstEnumerator *by;          // The value or group of the check
    Ast           *site;        // The check
    EnclosingLoop *loop;        // The loop the check is in: x can't be given another value in a loop inside the narrowing
} Narrowing;

#define GENERIC_DEPTH_LIMIT 64

bool  check_block(Typer *typer, AstBlock *block);
bool  check_statement(Typer *typer, Ast *stmt);
bool  check_break_or_continue(Typer *typer, AstBreakOrContinue *boc);
Type *check_expression(Typer *typer, AstExpr *expr, Type *ctx_type);
Type *check_binary(Typer *typer, AstBinary *binary, Type *ctx_type);
Type *check_unary(Typer *typer, AstUnary *unary, Type *ctx_type);
Type *check_cast(Typer *typer, AstCast *cast, Type *ctx_type);
Type *check_literal(Typer *typer, AstLiteral *literal, Type *ctx_type);
static Type *check_type_value(Typer *typer, AstTypeValue *value);
Type *check_struct_literal(Typer *typer, AstStructLiteral *struct_literal, Type *ctx_type);
Type *check_enum_literal(Typer *typer, AstEnumLiteral *enum_literal, Type *ctx_type);
Type *check_member_access(Typer *typer, AstMemberAccess * ma);
bool  is_optional_type(Type *type);
bool  is_standard_collection(Type *type, const char *name);
Type *optional_inner_type(Type *type);
int   optional_present_offset(Type *type);
Type *check_optional_chain(Typer *typer, AstExpr *whole, AstMemberAccess *ma);
bool  types_fit_either_way(Type *wanted, Type *given);
int   embedded_offset(TypeStruct *outer, TypeStruct *inner, int depth);
static void hint_optional_unwrap(Typer *typer, Type *wanted, Type *given);
static void hint_error_embed(Typer *typer, Type *wanted, Type *given);
static AstExpr *tree_string(Typer *typer, char *text, Ast *at);
static AstExpr *tree_integer(Typer *typer, long long value, Ast *at);
static AstExpr *tree_bool(Typer *typer, bool value, Ast *at);
static AstExpr *tree_call(Typer *typer, char *name, AstExpr **args, int count, Ast *at);
static const char *tree_operator(TokenType op);
static const char *tree_unary_operator(AstUnary *unary);
static const char *code_operator(AstExpr *node);
static AstExpr *tree_enum_value(Typer *typer, const char *name, Ast *at);
static Type *error_type(Typer *typer);
static bool is_null_type(Type *type);
static bool is_void_pointer_to_typed(Type *wanted, Type *given);
bool value_fits(Type *wanted, Type *given);
Type *check_typeof(Typer *typer, AstTypeof *ast_typeof);
Type *check_enum_defn(Typer *typer, AstEnum *ast_enum);
Type *check_enum_values(Typer *typer, AstEnum *ast_enum);
Type *check_function_defn(Typer *typer, AstFunctionDefn *func_defn);
static Type *check_run(Typer *typer, AstRun *run);
static void fold_type_descriptor_reads(Typer *typer, AstExpr **ptr);
static Type *run_and_keep_value(Typer *typer, AstRun *run, Type *type);
AstEnumerator *find_enum_member(AstEnum *enum_defn, char *name);
static AstFunctionDefn *find_enum_static(Typer *typer, TypeEnum *enum_type, char *name);
static Type *read_enum_static(Typer *typer, AstMemberAccess *ma, AstFunctionDefn *func, TypeEnum *enum_type);
static Type *check_insert(Typer *typer, AstInsert *insert, Type *ctx_type);

char *type_to_str(Type *type);
bool types_are_equal(Type *lhs, Type *rhs);
bool check_constraint(Typer *typer, AstFunctionDefn *generic, AstIdentifier *type_param, Type *type, Ast *site);
bool is_interface_type(Type *type);
const char *interface_mismatch(Typer *typer, TypeStruct *interface, Type *given, char *why, int size);
void explain_interface_mismatch(Typer *typer, Type *wanted, Type *given, AstExpr *expr);
DynamicArray interface_methods(TypeStruct *interface);
AstFunctionDefn *method_for_interface(Typer *typer, Type *type, char *name);
AstFunctionDefn *instantiate_generic_function(Typer *typer, AstFunctionDefn *generic, DynamicArray type_args, Ast *site);
bool can_cast_implicitly(Type *from, Type *to);
bool can_cast_explicitly(Type *from, Type *to);
bool is_bitwise_operator(TokenType op);
bool is_comparison_operator(TokenType op);
bool is_boolean_operator(TokenType op);
bool is_untyped_type(Type *type);
bool is_untyped_literal(AstExpr *expr);
bool is_literal_identifier(AstExpr *expr);
bool is_non_constant_identifier_found_inside_current_function(Typer *typer, AstIdentifier *ident);
static bool is_frame_closure(Typer *typer, AstExpr *expr);
static bool check_closures_for_c(Typer *typer, AstFunctionCall *call);
static AstIdentifier *place_variable(Typer *typer, AstExpr *place);
static bool check_not_capture(Typer *typer, AstExpr *place);
static bool fold_condition(Typer *typer, AstExpr *condition, bool *value);
static AstExpr *code_unwrap(AstExpr *expr);
static const char *code_kind(AstExpr *expr);
static int tree_kind_of(AstExpr *expr);
static AstExpr *short_lambda_body(AstFunctionDefn *lambda);
static AstExpr *eval_value(struct AstRun *run);
static AstExpr *case_arm_value(AstCase *ast_case);
static AstExpr *code_child(AstExpr *part, char *member);
static char *decoded_string_literal(const char *data, int length);
static int code_first_argument(AstFunctionCall *call);
static int code_argument_count(AstFunctionCall *call);
static AstArgument *code_argument(AstFunctionCall *call, int index);
static char *code_argument_name(AstFunctionCall *call, AstArgument *arg);
static char *code_variadic_name(AstFunctionCall *call);
static AstExpr *known_code(Typer *typer, AstExpr *expr, AstIdentifier **from);

static void mark_runs_only_as_tree(Typer *typer);
bool always_returns(Ast *stmt);
static bool always_exits(Ast *stmt);
static void push_narrowings(Typer *typer, AstExpr *condition, bool when_true);
static void pop_narrowings(Typer *typer, int count);
static AstExpr *tree_null(Typer *typer, Ast *at);
static AstExpr *kind_holder_variable(AstExpr *left);
static Type *ast_type(Typer *typer, char *name, Ast *at);
static bool embeds_first(struct TypeStruct *outer, struct TypeStruct *inner);
static void hint_code_of_ast(Typer *typer, const char *name);
static Type *code_value_type(Typer *typer, Type *type, Ast *at);
static bool code_is_node(Typer *typer, AstExpr *value, AstIdentifier *param, const char *function);
static Type *narrowed_type(Typer *typer, AstIdentifier *variable);
static bool in_enum_group(AstEnumerator *etor, AstEnumerator *group);
static bool check_enum_groups(Typer *typer, AstEnum *ast_enum);
static bool check_kind_enum(Typer *typer, AstEnum *ast_enum);
static Type *pointer_to(Typer *typer, Type *type);
static void push_narrowings(Typer *typer, AstExpr *condition, bool when_true);
static AstEnumerator *find_enum_group(AstEnum *enum_defn, char *name);
static void pop_narrowings(Typer *typer, int count);
static Type *narrowed_type(Typer *typer, AstIdentifier *variable);
static bool end_narrowings(Typer *typer, AstIdentifier *variable, Ast *at);
static bool check_known_declaration(Typer *typer, AstDeclaration *decl, bool *handled);
void statically_cast_literal(AstLiteral *untyped_literal, Type *cast_into);
void reserve_local_storage(AstFunctionDefn *func_defn, int size);
void reserve_temporary_storage(AstFunctionDefn *func_defn, int size);
void reset_temporary_storage(AstFunctionDefn *func_defn);
AstIdentifier *get_struct_member(AstStruct *struct_defn, char *name);
bool check_attribute_value(Typer *typer, AstStructLiteral *value);
static bool is_compile_time_attribute(Typer *typer, Type *type);
bool is_constant_value(AstExpr *expr);
AstIdentifier *union_variant(TypeStruct *union_type, char *name);
AstExpr *union_kind_value(Typer *typer, AstIdentifier *variant, Ast *at);
AstStructLiteral *make_union_literal(Typer *typer, TypeStruct *union_type, AstIdentifier *variant, Ast *at);
AstIdentifier *make_identifier_from_string(Parser *parser, const char *name, Type *type);
static AstLiteral *implied_member_name(AstExpr *value);
bool check_union_switch(Typer *typer, AstSwitch *sw, AstIdentifier *subject, TypeStruct *union_type, bool by_pointer, AstBlock *lowered, AstBlock *scope_before);
AstBinary *make_binary(Typer *typer, TokenType op, AstExpr *left, AstExpr *right, Ast *at);
AstUnary *generate_address_of_value(Typer *typer, AstExpr *value);
Type *check_switch_expression(Typer *typer, AstSwitch *sw, Type *ctx_type);
bool check_switch_arm(Typer *typer, AstSwitchArm *arm);
bool check_switch(Typer *typer, AstSwitch *sw);
bool check_struct_defn(Typer *typer, AstStruct *ast_struct);
bool import_declarations(Parser *parser, AstImport *import, AstFile *to_file);
Type *make_newtype(Typer *typer, Type *base, AstIdentifier *ident);
bool check_type_alias(Typer *typer, AstDeclaration *decl);
bool register_method_early(Typer *typer, AstFile *file, AstDeclaration *decl);
static char *qualified_declaration_name(AstIdentifier *ident);
void add_used_namespace(Typer *typer, AstFile *file, Namespace *ns);
TypeStruct *instantiate_generic_struct(Typer *typer, TypeGenericInstance *instance);
Type *copy_type(Typer *typer, Type *type);
Type *resolve_type(Typer *typer, Type *type);
bool is_generic_function(AstFunctionDefn *func_defn);
void append_mangled_name(StringBuilder *sb, char *name);
Type *solidify_untyped_type(Type *untyped_type);
Type *solidify_untyped_expr(AstExpr *expr, Type *untyped_type);
Type *check_generic_function_defn(Typer *typer, AstFunctionDefn *generic);
AstFunctionDefn *instantiate_generic_function_call(Typer *typer, AstFunctionCall *call, AstFunctionDefn *generic);
Type *check_short_lambda(Typer *typer, AstFunctionDefn *lambda, Type **param_types, int count, Type *return_type);
Type *check_lambda_expression(Typer *typer, AstFunctionDefn *lambda, Type *ctx_type);
static Type *check_short_lambda_as(Typer *typer, AstFunctionDefn *lambda, Type *ctx_type);
bool register_method(Typer *typer, AstFunctionDefn *method, TypeStruct *receiver_struct);
TypeStruct *method_holder_of(Typer *typer, Type *type);
PrimitiveKind canonical_primitive_kind(PrimitiveKind kind);
AstIdentifier *find_method(TypeStruct *struct_type, char *name);
AstFunctionCall *generate_method_call(Typer *typer, AstExpr *receiver, char *name, AstExpr **args, int arg_count);
Type *check_collection_index(Typer *typer, AstArrayAccess *array_ac, TypeStruct *collection, bool place);
Type *check_collection_literal(Typer *typer, AstArrayLiteral *lit, TypeStruct *collection);
AstExpr *collection_as_slice(Typer *typer, AstExpr *expr, Type *wanted);
TypeStruct *instantiate_standard_collection(Typer *typer, char *name, Type *arg0, Type *arg1, Ast *site);
AstArgument *generate_argument_from_expr(Typer *typer, AstExpr *expr);
bool struct_is_comparable(TypeStruct *struct_type, AstIdentifier **bad_member);
bool register_slice_method(Typer *typer, AstFunctionDefn *generic);
AstFunctionDefn *find_slice_method(Typer *typer, const char *name);
const char *interface_giving(Typer *typer, const char *name);
bool implements_collection_interface(Typer *typer, TypeStruct *type, const char *name);
static bool is_iterable(Typer *typer, TypeStruct *type);
bool register_generic_method(Typer *typer, AstFunctionDefn *generic);
bool register_methods_early(Typer *typer, AstFile *file);
DynamicArray *implemented_interfaces(Typer *typer, TypeStruct *holder, Type *self_type);
AstIdentifier *given_method(Typer *typer, TypeStruct *holder, Type *self_type, char *name);
bool is_sub_interface(Typer *typer, TypeStruct *child, TypeStruct *parent);
bool check_struct_statement(Typer *typer, AstStruct *ast_struct);
char *type_identity(Type *type);
AstIdentifier *resolve_qualified_name(Typer *typer, AstExpr *expr, bool *failed);
AstIdentifier *lookup_type_identifier(Typer *typer, char *name, Ast *site);
AstIdentifier *find_namespace_declaration(Namespace *ns, char *name);
bool check_namespace_files(Typer *typer, Namespace *ns);
bool add_import_names(Typer *typer, AstFile *file, AstImport *import);
static bool add_import_names_once(Typer *typer, AstFile *file, AstImport *import);
bool prepare_file_scope(Typer *typer, AstFile *file);
bool is_declared_by(AstIdentifier *ident, AstFile *file);
static AstFile *declaring_file(AstFile *file);
bool report_if_not_visible(Typer *typer, AstIdentifier *ident, Ast *site);
bool report_if_extension_not_seen(Typer *typer, AstFunctionDefn *method, Ast *site);
void report_if_deprecated(Typer *typer, AstIdentifier *ident, Ast *site);
AstLiteral *make_resolved_identifier_literal(Typer *typer, AstIdentifier *ident, Ast *at);
AstFunctionDefn *readonly_self_method(Typer *typer, AstExpr *expr);
AstFunctionDefn *readonly_self_place(Typer *typer, AstExpr *expr);
void report_readonly_self(Typer *typer, Ast *at, AstFunctionDefn *method, const char *action, AstExpr *place);
void append_place_text(StringBuilder *sb, AstExpr *expr);
bool check_declaration(Typer *typer, AstDeclaration *decl);
bool check_defer(Typer *typer, AstDefer *defer);
static bool check_condition_type(Typer *typer, AstExpr *expr, Type *type);
bool check_try(Typer *typer, AstTry *ast_try);
bool check_throw(Typer *typer, AstThrow *ast_throw);
bool is_error_type(Typer *typer, Type *type);
Type *throw_error_result(Typer *typer, AstFunctionCall *call, TypeTuple *tuple);
bool is_embedding_error_type(Typer *typer, Type *type);
bool is_c_string_type(Type *type);
bool identifier_is_type(AstIdentifier *ident);
Type *resolve_anonymous_type(Typer *typer, Type *type);
AstExpr *member_default_value(AstIdentifier *member);
bool desugar_key_value_for(Typer *typer, AstFor *ast_for);
bool check_declaration_of(Typer *typer, AstIdentifier *ident);
static bool may_have_operators(Type *type);
static int compound_assignment_operator(AssignOp op);
static void report_missing_operator(Typer *typer, Ast *at, int token, Type **operands, int count);
static bool check_operator_assignment(Typer *typer, AstAssignment *assign, Type *lhs_type, Type *expr_type, bool *handled);
static bool check_operator_signature(Typer *typer, AstFunctionDefn *op);
static char *operator_symbol_name(AstFunctionDefn *op);
AstIdentifier *get_struct_method(AstStruct *struct_defn, char *name);

AstCast *generate_cast_to_any(Typer *typer, AstExpr *expr);

void push_enclosing_function(Typer *typer, AstFunctionDefn *func_defn);
void pop_enclosing_function(Typer *typer);

Typer typer_init(Parser *parser, ConstEvaluator *ce) {
    Typer typer = {0};
    typer.parser = parser;
    typer.const_evaluator = ce;

    typer.current_file        = NULL;
    typer.current_scope       = NULL;
    typer.enclosing_function  = NULL;
    typer.enclosing_function_stack = da_init(2, sizeof(AstFunctionDefn *));
    typer.enclosing_loop      = NULL;
    typer.inside_declaration  = NULL;
    typer.struct_wait_list    = da_init(8, sizeof(AstIdentifier *));
    typer.anonymous_types     = da_init(8, sizeof(Type *));

    return typer;
}

void typer_restore_state(Typer *typer, Typer saved_state) {
    typer->current_file        = saved_state.current_file;
    typer->current_scope       = saved_state.current_scope;
    typer->enclosing_function  = saved_state.enclosing_function;
    typer->enclosing_function_stack = saved_state.enclosing_function_stack;
    typer->enclosing_loop      = saved_state.enclosing_loop;
    typer->array_literal_depth = saved_state.array_literal_depth;

    // @Cleanup @CopyPasta :CopyPasteCurrentFile 
    typer->parser->current_file  = saved_state.current_file;
    typer->parser->current_scope = saved_state.current_scope;
}

// Adds the declarations of the other files of the same namespace to a file's scope. A namespace shares its declarations, also the private ones
bool import_namespace_siblings(Typer *typer, AstFile *file) {
    Parser *parser = typer->parser;
    for (int i = 0; i < file->ns->files.count; i++) {
        AstFile *sibling = ((AstFile **)file->ns->files.items)[i];
        if (sibling == file) continue;

        for (int j = 0; j < sibling->scope->identifiers.count; j++) {
            AstIdentifier *ident = ((AstIdentifier **)sibling->scope->identifiers.items)[j];
            if (!is_declared_by(ident, sibling)) continue; // Only what the sibling declares itself

            AstIdentifier *existing = find_identifier_in_scope(file->scope, ident->name);
            if (existing == ident) continue;
            if (existing && declaring_file(existing->head.file) == file) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)existing, "Redeclaration of '%s' in the namespace '%s'", ident->name, file->ns->name);
                report_error_ast(parser, LABEL_NOTE, (Ast *)ident, "Here is the other declaration, in another file of the namespace");
                return false;
            }
            if (existing) continue;
            da_append(&file->scope->identifiers, ident);
        }
    }
    return true;
}

//
// Going on after an error. When a statement fails, the typer goes back to the state before it and checks the next one,
// so one mistake doesn't hide the rest of the program from an editor (the index) or from the errors. A declaration that
// failed is marked, and a name of it without a type is poisoned: using it fails without another error
//

typedef struct TyperState {
    AstFile         *current_file;
    AstBlock        *current_scope;
    AstFunctionDefn *enclosing_function;
    EnclosingLoop   *enclosing_loop;
    DynamicArray     enclosing_function_stack;
    int              enclosing_function_count;
    AstDeclaration  *inside_declaration;
    AstExtern       *inside_extern_block;
    int              array_literal_depth;
    bool             checking_callee;
    bool             checking_place;
    bool             current_place;
    bool             checking_member_default;
    int              struct_check_depth;
} TyperState;

static TyperState save_typer_state(Typer *typer) {
    return (TyperState){
        .current_file             = typer->current_file,
        .current_scope            = typer->current_scope,
        .enclosing_function       = typer->enclosing_function,
        .enclosing_loop           = typer->enclosing_loop,
        .enclosing_function_stack = typer->enclosing_function_stack,
        .enclosing_function_count = typer->enclosing_function_stack.count,
        .inside_declaration       = typer->inside_declaration,
        .inside_extern_block      = typer->inside_extern_block,
        .array_literal_depth      = typer->array_literal_depth,
        .checking_callee          = typer->checking_callee,
        .checking_place           = typer->checking_place,
        .current_place            = typer->current_place,
        .checking_member_default  = typer->checking_member_default,
        .struct_check_depth       = typer->struct_check_depth,
    };
}

static void restore_typer_state(Typer *typer, TyperState *state) {
    typer->current_file        = state->current_file;
    typer->current_scope       = state->current_scope;
    typer->enclosing_function  = state->enclosing_function;
    typer->enclosing_loop      = state->enclosing_loop;
    // The stack may have been reallocated, but it is the same stack
    if (typer->enclosing_function_stack.count > state->enclosing_function_count) typer->enclosing_function_stack.count = state->enclosing_function_count;
    typer->inside_declaration  = state->inside_declaration;
    typer->inside_extern_block = state->inside_extern_block;
    typer->array_literal_depth = state->array_literal_depth;
    typer->checking_callee     = state->checking_callee;
    typer->checking_place      = state->checking_place;
    typer->current_place       = state->current_place;
    typer->checking_member_default = state->checking_member_default;
    typer->struct_check_depth  = state->struct_check_depth;

    // @Cleanup @CopyPasta :CopyPasteCurrentFile
    typer->parser->current_file  = state->current_file;
    typer->parser->current_scope = state->current_scope;
}

// Marks a declaration that failed to check. Its names without a type can't be used, e.g a method whose signature has
// an error. Errors about them not being there (e.g 'm.size()') are not reported either, see is_poisoned_name()
static void poison_declaration(Parser *parser, AstDeclaration *decl) {
    decl->head.flags |= AST_FLAG_HAS_ERRORS;
    for (int i = 0; i < decl->idents.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
        // A function with a type can still be called, e.g one with an error in its body. Other names can't be used,
        // e.g 'xs: [..]Thing;' when Thing has an error
        bool is_function = decl->head.flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN;
        if (!is_function || ident->type == NULL) ident->flags |= IDENTIFIER_IS_POISONED;
        if (parser->poisoned_names.capacity == 0) parser->poisoned_names = da_init(16, sizeof(char *));
        da_append(&parser->poisoned_names, ident->name);
    }
}

static void poison_statement(Parser *parser, Ast *stmt) {
    if (stmt->kind == AST_DECLARATION) poison_declaration(parser, (AstDeclaration *)stmt);
    else stmt->flags |= AST_FLAG_HAS_ERRORS;
}

// An error was reported, so an internal error is likely to come from it
static bool errors_reported(void) {
    if (diagnostics.muted > 0) return true; // e.g while index_unused_generics() checks with stand-in types
    for (int i = 0; i < diagnostics.count; i++) {
        if (diagnostics.items[i].label == LABEL_ERROR) return true;
    }
    return false;
}

static bool is_poisoned(AstIdentifier *ident) {
    if (ident->flags & IDENTIFIER_IS_POISONED) return true;
    return ident->imported_from && (ident->imported_from->flags & IDENTIFIER_IS_POISONED);
}

// Checks a statement. After an error, the state is as before it, so the next statement can be checked
static bool run_insert_now(Typer *typer, AstInsert *insert);

static bool check_statement_and_recover(Typer *typer, Ast *stmt) {
    if (stmt->flags & AST_FLAG_HAS_ERRORS) return false; // Failed when it was checked before e.g by a use of it
    TyperState state = save_typer_state(typer);
    bool ok = check_statement(typer, stmt);
    if (!ok) {
        restore_typer_state(typer, &state);
        poison_statement(typer->parser, stmt);
    }
    return ok;
}

static Typer *active_typer; // The typer of the program, for types_are_equal, which looks up the methods of a type for an interface

bool check_file(Typer *typer, AstFile *ast_file) {
    active_typer = typer;
    // Files can use each other, so a file that is being checked is not checked again
    if (ast_file->check_state != 0) return true;
    ast_file->check_state = 1;

    typer->current_file        = ast_file;
    typer->current_scope       = ast_file->scope;
    typer->enclosing_function  = NULL;
    typer->enclosing_function_stack = da_init(2, sizeof(AstFunctionDefn *));
    typer->enclosing_loop      = NULL;
    typer->inside_declaration  = NULL;
    typer->array_literal_depth = 0;

    // @Cleanup @CopyPasta :CopyPasteCurrentFile 
    typer->parser->current_file  = ast_file;
    typer->parser->current_scope = ast_file->scope;

    // Done for every file before any is checked (prepare_program), unless the compiler checks only some, e.g for an editor
    bool all_ok = prepare_file_scope(typer, ast_file);
    if (!ast_file->methods_registered) {
        ast_file->methods_registered = true;
        if (!register_methods_early(typer, ast_file)) all_ok = false; // A method with an error is skipped
    }

    // The imports first, as the other files of the namespace, which are checked next, can use declarations of this one
    // that need them, e.g 'use c;' of std/fmt/print.sd when it is the main file
    for (int i = 0; i < ast_file->statements.count; i++) {
        Ast *stmt = ((Ast **)(ast_file->statements.items))[i];
        if (stmt->kind == AST_IMPORT && !check_statement_and_recover(typer, stmt)) all_ok = false;
    }

    // The insertcode's at the top of this file and the others of its namespace, before those are checked, which may use
    // what their code declares. Usually done by run_inserts_early(), but not for a file parsed after it
    if (typer->parser->inserts_early_done) {
        DynamicArray *inserts = &typer->parser->inserts;
        for (int i = 0; i < inserts->count; i++) {
            AstInsert *insert = ((AstInsert **)inserts->items)[i];
            AstFile *in = insert->head.head.file;
            if (!insert->is_top_level || insert->generated || insert->running) continue;
            if (in != ast_file && !(ast_file->ns && in && in->ns == ast_file->ns)) continue;
            Typer before = *typer;
            if (!run_insert_now(typer, insert)) all_ok = false;
            typer_restore_state(typer, before);
            typer->enclosing_function_stack = before.enclosing_function_stack;
        }
    }

    // The other files of the namespace e.g so that their methods are registered
    if (ast_file->ns) {
        Typer saved_state = *typer;
        bool siblings_ok = check_namespace_files(typer, ast_file->ns);
        typer_restore_state(typer, saved_state);
        typer->enclosing_function_stack = saved_state.enclosing_function_stack;
        if (!siblings_ok) return false;
    }

    // After an error, the other statements are still checked
    for (int i = 0; i < ast_file->statements.count; i++) {
        Ast *stmt = ((Ast **)(ast_file->statements.items))[i];
        if (stmt->kind == AST_IMPORT) continue; // Done above
        if (!check_statement_and_recover(typer, stmt)) all_ok = false;
    }

    // The bases and the subtypes of the kind enums, 'NodeKind :: enum: Node', also when no kind narrows
    for (int i = 0; i < ast_file->statements.count; i++) {
        Ast *stmt = ((Ast **)(ast_file->statements.items))[i];
        if (stmt->kind != AST_ENUM || !((AstEnum *)stmt)->base || ((AstEnum *)stmt)->base_checked) continue;
        if (!(stmt->flags & AST_FLAG_IS_TYPE_CHECKED)) continue;   // Its errors are reported
        Typer current_state = *typer;
        if (!check_kind_enum(typer, (AstEnum *)stmt)) all_ok = false;
        typer_restore_state(typer, current_state);
    }

    ast_file->check_state = 2;
    return all_ok && !ast_file->has_syntax_errors;
}

// Puts the names that a file sees in its scope: the declarations of the other files of its namespace, those of the files
// it imports, and the names that its imports and uses give. A file sees nothing else, but the prelude. Once per file
static bool run_insert_now(Typer *typer, AstInsert *insert);

bool prepare_file_scope(Typer *typer, AstFile *file) {
    if (file->scope_prepared) return file->scope_ok;
    file->scope_prepared = true;

    AstFile  *current_file  = typer->current_file;
    AstBlock *current_scope = typer->current_scope;
    typer->current_file          = file;
    typer->current_scope         = file->scope;
    typer->parser->current_file  = file;
    typer->parser->current_scope = file->scope;

    bool ok = true;
    if (file->ns && !import_namespace_siblings(typer, file)) ok = false;

    // The imported files and namespaces aren't checked for this, as one of them can import this file back. E.g
    // std/prelude/collections/list.sd as the main file: a file that it imports through others uses List<T>, whose
    // 'allocator: Allocator' is looked up from list.sd before its import of allocator.sd is checked
    for (int i = 0; i < file->imports.count; i++) {
        AstImport *import = ((AstImport **)file->imports.items)[i];
        if (import->failed) continue;
        if (import->kind == IMPORT_FILE) {
            if (!import->imported_file || import->declarations_imported) continue;
            import->declarations_imported = true;
            import->declarations_ok       = import_declarations(typer->parser, import, file);
            if (!import->declarations_ok) ok = false;
        } else if (import->ns) {
            if (!add_import_names(typer, file, import)) ok = false;   // e.g 'use c;' of allocator.sd
        }
    }

    typer->current_file          = current_file;
    typer->current_scope         = current_scope;
    typer->parser->current_file  = current_file;
    typer->parser->current_scope = current_scope;
    file->scope_ok = ok;

    // A file of the program that is parsed after the early pass, e.g of a namespace it imports: the insertcode's at its
    // top run now, so the files that use it see their declarations
    if (typer->parser->inserts_early_done) {
        DynamicArray *inserts = &typer->parser->inserts;
        for (int i = 0; i < inserts->count; i++) {
            AstInsert *insert = ((AstInsert **)inserts->items)[i];
            if (insert->head.head.file == file && insert->is_top_level && !insert->generated && !run_insert_now(typer, insert)) ok = false;
        }
    }
    return ok;
}

// Before anything is checked, each file gets the names that it sees, and then every method of the program is put on its
// type. So which methods a value has doesn't depend on the order the files are checked in. False when there were errors,
// which are reported, and the checking goes on
bool prepare_program(Typer *typer, DynamicArray files) {
    bool ok = true;
    for (int i = 0; i < files.count; i++) {
        if (!prepare_file_scope(typer, ((AstFile **)files.items)[i])) ok = false;
    }
    for (int i = 0; i < files.count; i++) {
        AstFile *file = ((AstFile **)files.items)[i];
        if (file->methods_registered) continue;
        file->methods_registered = true;
        typer->current_file          = file;
        typer->current_scope         = file->scope;
        typer->parser->current_file  = file;
        typer->parser->current_scope = file->scope;
        if (!register_methods_early(typer, file)) ok = false;
    }
    return ok;
}

void dump_scope_levels(AstBlock *scope) {
    AstBlock *s = scope;
    while (s) {
        for (int i = 0; i < s->identifiers.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)s->identifiers.items)[i];
            printf("(#%d, %s, Ln %d, Col %d)\n", s->scope_number, ident->name, ident->head.start.line, ident->head.start.col);
        }
        s = s->parent;
        printf("\n");
    }
}

void dump_struct(AstStruct *struct_defn) {
    printf("%s :: struct {\n", struct_defn->identifier->name);

    DynamicArray members = struct_defn->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        printf("    %s: %s;\n", member->name, type_to_str(member->type));
    }
    printf("}\n");
}

bool import_declarations(Parser *parser, AstImport *import, AstFile *to_file) {
    AstFile *from_file = import->imported_file;

    // compiler.error and the rest of std/prelude/compiler.sd are only written with their namespace: error is a type too
    if (import->is_prelude && from_file == parser->compiler_file) return true;

    for (int i = 0; i < from_file->scope->identifiers.count; i++) {
        AstIdentifier *src_ident = ((AstIdentifier **)from_file->scope->identifiers.items)[i];

        // Don't include the identifier if it does not originate from the file it self
        if (!is_declared_by(src_ident, from_file)) {
            continue;
        }
        if (src_ident->flags & IDENTIFIER_IS_PRIVATE) {
            continue;
        }

        // A file's own declarations win over the standard collections it imports, so a file can have its own List
        if (import->is_prelude && find_identifier_in_scope(to_file->scope, src_ident->name)) {
            continue;
        }

        AstIdentifier *existing = add_identifier_to_scope(parser, to_file->scope, src_ident);

        if (existing == src_ident) {
            continue;
        }

        if (existing != NULL) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)src_ident, "Import of identifier '%s' conflicts with existing identifier", src_ident->name);
            report_error_ast(parser, LABEL_NOTE, (Ast *)existing, "Here is the existing identifier ...");
            report_error_ast(parser, LABEL_HINT, (Ast *)import, "Either namespace the import or rename one of the identifiers in the files");
            return false;
        }
    }

    return true;
}

bool check_namespace_files(Typer *typer, Namespace *ns) {
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *file = ((AstFile **)ns->files.items)[i];
        if (file->check_state != 0) continue;

        // A file with errors still gives its declarations to the namespace. The errors are reported, so the program fails
        Typer current_state = *typer;
        check_file(typer, file);
        typer_restore_state(typer, current_state);
        typer->enclosing_function_stack = current_state.enclosing_function_stack;
    }
    return true;
}

// Names that a file gets from its imports belong to the file, but are not its declarations e.g the 'm' of 'import math as m;'
// The file whose declaration it is: of code an insertcode made, the file of the insertcode, see generated_for
static AstFile *declaring_file(AstFile *file) {
    return file && file->generated_for ? file->generated_for : file;
}

bool is_declared_by(AstIdentifier *ident, AstFile *file) {
    if (declaring_file(ident->head.file) != declaring_file(file)) return false;
    return !(ident->flags & (IDENTIFIER_IS_NAMESPACE | IDENTIFIER_IS_IMPORTED_NAME | IDENTIFIER_IS_AMBIGUOUS));
}

// A public declaration of a namespace (or a private one, for code in the same namespace), or NULL
static uint64_t namespace_name_hash(char *name) {
    uint64_t hash = 1469598103934665603ull;
    for (char *c = name; *c; c++) hash = (hash ^ (uint8_t)*c) * 1099511628211ull;
    return hash;
}

static void namespace_remember(Namespace *ns, AstIdentifier *ident) {
    if (ns->found_count * 2 >= ns->found_size) {
        int old_size = ns->found_size;
        AstIdentifier **old = ns->found;
        ns->found_size  = old_size ? old_size * 2 : 64;
        ns->found       = calloc(ns->found_size, sizeof(AstIdentifier *));
        ns->found_count = 0;
        for (int i = 0; i < old_size; i++) if (old[i]) namespace_remember(ns, old[i]);
        free(old);
    }
    uint64_t i = namespace_name_hash(ident->name) & (ns->found_size - 1);
    while (ns->found[i]) i = (i + 1) & (ns->found_size - 1);
    ns->found[i] = ident;
    ns->found_count++;
}

// The declaration of the name in the namespace. A declaration that is found is remembered: files and declarations are
// only added after the others, so it stays the first one with the name
AstIdentifier *find_namespace_declaration(Namespace *ns, char *name) {
    if (ns->found_size) {
        uint64_t i = namespace_name_hash(name) & (ns->found_size - 1);
        while (ns->found[i]) {
            if (strcmp(ns->found[i]->name, name) == 0) return ns->found[i];
            i = (i + 1) & (ns->found_size - 1);
        }
    }
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *file = ((AstFile **)ns->files.items)[i];
        for (int j = 0; j < file->scope->identifiers.count; j++) {
            AstIdentifier *ident = ((AstIdentifier **)file->scope->identifiers.items)[j];
            if (is_declared_by(ident, file) && strcmp(ident->name, name) == 0) {
                namespace_remember(ns, ident);
                return ident;
            }
        }
    }
    return NULL;
}

char *namespace_of(AstIdentifier *ident) {
    if (ident->head.file && ident->head.file->ns) return ident->head.file->ns->name;
    return ident->head.file ? ident->head.file->absolute_path : "?";
}

bool is_prelude_identifier(Typer *typer, AstIdentifier *ident) {
    Parser *parser = typer->parser;
    AstFile *file  = ident->head.file;
    if (file == NULL) return false;
    if (parser->collections_ns && file->ns == parser->collections_ns) return true;
    if (file == parser->any_file) return true;
    if (file == parser->ast_file) return true;
    if (file == parser->errors_file) return true;
    if (file == parser->assert_file) return true;
    if (file == parser->compiler_file) return true;
    if (file == parser->allocator_file || file == parser->thread_blocks_file) return true;
    if (parser->runtime_file_path && strcmp(file->absolute_path, parser->runtime_file_path) == 0) return true;
    if (parser->builtin_string_file_path && strcmp(file->absolute_path, parser->builtin_string_file_path) == 0) return true;
    if (parser->slices_file_path && strcmp(file->absolute_path, parser->slices_file_path) == 0) return true;
    if (parser->any_file_path && strcmp(file->absolute_path, parser->any_file_path) == 0) return true;
    return false;
}

void replace_in_scope(AstBlock *scope, AstIdentifier *old_ident, AstIdentifier *new_ident) {
    for (int i = 0; i < scope->identifiers.count; i++) {
        if (((AstIdentifier **)scope->identifiers.items)[i] == old_ident) {
            ((AstIdentifier **)scope->identifiers.items)[i] = new_ident;
            return;
        }
    }
}

// Adds a declaration that 'use' brings into a file. The file's own declarations and explicit imports win over it, and it wins over the prelude.
// Two different declarations with the same name from 'use' are ambiguous, which is an error where the name is used
void add_used_identifier(Typer *typer, AstFile *file, AstIdentifier *ident) {
    AstIdentifier *existing = find_identifier_in_scope(file->scope, ident->name);
    if (existing == NULL) {
        da_append(&file->scope->identifiers, ident);
        return;
    }
    if (existing == ident) return;
    if (declaring_file(existing->head.file) == file) return;
    if (existing->flags & (IDENTIFIER_IS_IMPORTED_NAME | IDENTIFIER_IS_NAMESPACE)) return;

    // A use wins over the prelude, whichever of them comes first
    if (is_prelude_identifier(typer, existing)) {
        replace_in_scope(file->scope, existing, ident);
        return;
    }
    if (is_prelude_identifier(typer, ident)) return;

    if (existing->flags & IDENTIFIER_IS_AMBIGUOUS) {
        for (int i = 0; i < existing->ambiguous.count; i++) {
            if (((AstIdentifier **)existing->ambiguous.items)[i] == ident) return;
        }
        da_append(&existing->ambiguous, ident);
        return;
    }

    AstIdentifier *ambiguous = ast_allocate(typer->parser, sizeof(AstIdentifier));
    ambiguous->head      = existing->head;
    ambiguous->head.file = file;
    ambiguous->name      = existing->name;
    ambiguous->flags     = IDENTIFIER_IS_AMBIGUOUS | IDENTIFIER_IS_RESOLVED;
    ambiguous->scope     = file->scope;
    ambiguous->ambiguous = da_init(2, sizeof(AstIdentifier *));
    da_append(&ambiguous->ambiguous, existing);
    da_append(&ambiguous->ambiguous, ident);
    replace_in_scope(file->scope, existing, ambiguous);
}

// Adds a name that an import gives a file e.g the 'm' of 'import math as m;' or the 'sin' of 'import math.sin;'
bool add_imported_name(Typer *typer, AstFile *file, AstIdentifier *ident, AstImport *import) {
    AstIdentifier *existing = find_identifier_in_scope(file->scope, ident->name);
    if (existing && (declaring_file(existing->head.file) == file || (existing->flags & (IDENTIFIER_IS_IMPORTED_NAME | IDENTIFIER_IS_NAMESPACE)))) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)import, "The import of '%s' conflicts with another '%s'", ident->name, ident->name);
        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)existing, "Here is the other '%s'", ident->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Give the import another name with 'as' e.g import %s as other;", import->path);
        return false;
    }
    if (existing) {
        replace_in_scope(file->scope, existing, ident);
    } else {
        da_append(&file->scope->identifiers, ident);
    }
    return true;
}

// The declarations of a namespace in the scope of a file, for 'use math;'. The private ones only in the same namespace
void add_used_namespace(Typer *typer, AstFile *file, Namespace *ns) {
    bool same_namespace = file->ns == ns;
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *ns_file = ((AstFile **)ns->files.items)[i];
        for (int j = 0; j < ns_file->scope->identifiers.count; j++) {
            AstIdentifier *ident = ((AstIdentifier **)ns_file->scope->identifiers.items)[j];
            if (!is_declared_by(ident, ns_file)) continue;
            if ((ident->flags & IDENTIFIER_IS_PRIVATE) && !same_namespace) continue;
            add_used_identifier(typer, file, ident);
        }
    }
}

bool check_namespace_import(Typer *typer, AstImport *import) {
    Namespace *ns = import->ns;

    Typer current_state = *typer;
    bool ok = check_namespace_files(typer, ns);
    if (!ok) return false;
    typer_restore_state(typer, current_state);

    // The path is a use of the namespace, or of the declaration for 'import math.sin;'
    char *last_part = strrchr(import->path, '.') ? strrchr(import->path, '.') + 1 : import->path;
    if (import->kind == IMPORT_NAME) {
        AstIdentifier *declaration = find_namespace_declaration(ns, import->name);
        if (declaration) index_name_use((Ast *)import, import->path_start, import->path_end, declaration);
    } else {
        index_namespace_use((Ast *)import, import->path_start, import->path_end, ns, last_part);
    }

    return add_import_names(typer, typer->current_file, import);
}

// The names an import of a namespace gives its file: the m of 'import math as m;', the sin of 'import math.sin;', or
// every public declaration of math for 'use math;'. Once per import: before anything is checked (prepare_file_scope),
// so the methods of the file can be put on types it imports, and again when the import is checked, which does nothing
bool add_import_names(Typer *typer, AstFile *file, AstImport *import) {
    if (import->names_added) return import->names_ok;
    import->names_added = true;
    import->names_ok    = add_import_names_once(typer, file, import);
    return import->names_ok;
}

static bool add_import_names_once(Typer *typer, AstFile *file, AstImport *import) {
    Parser    *parser = typer->parser;
    Namespace *ns     = import->ns;

    if (import->kind == IMPORT_USE) {
        add_used_namespace(typer, file, ns);
        return true;
    }

    if (import->kind == IMPORT_NAMESPACE) {
        char *last = strrchr(import->path, '.');
        AstIdentifier *ident = ast_allocate(parser, sizeof(AstIdentifier));
        ident->head.kind  = AST_IDENTIFIER;
        ident->head.file  = file;
        ident->head.start = import->head.start;
        ident->head.end   = import->head.end;
        ident->name       = import->alias ? import->alias : (last ? last + 1 : import->path);
        ident->flags      = IDENTIFIER_IS_NAMESPACE | IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_RESOLVED;
        ident->scope      = file->scope;
        ident->ns         = ns;
        return add_imported_name(typer, file, ident, import);
    }

    // import math.sin; or import math.sin as s;
    AstIdentifier *target = find_namespace_declaration(ns, import->name);
    if (target == NULL) {
        if (!is_poisoned_name(parser, import->name)) report_error_ast(parser, LABEL_ERROR, (Ast *)import, "'%s' is not declared in the namespace '%s'", import->name, ns->name);
        return false;
    }
    AstFile *current = typer->current_file;
    typer->current_file = file;
    bool visible = report_if_not_visible(typer, target, (Ast *)import);
    typer->current_file = current;
    if (!visible) return false;

    AstIdentifier *ident = ast_allocate(parser, sizeof(AstIdentifier));
    memcpy(ident, target, sizeof(AstIdentifier));
    ident->name          = import->alias ? import->alias : target->name;
    ident->flags        |= IDENTIFIER_IS_IMPORTED_NAME;
    ident->imported_from = target;
    return add_imported_name(typer, file, ident, import);
}

bool check_import(Typer *typer, AstImport *import) {
    if (import->failed) return true; // Reported when the files were loaded
    if (import->kind != IMPORT_FILE) {
        // import "fmt"; of a namespace of the standard library
        if (import->path_token.type == TOKEN_LITERAL_STRING) {
            report_error_ast(typer->parser, LABEL_WARNING, (Ast *)import, "import \"%s\"; is deprecated", import->string);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Write 'use %s;' to get all of its names, or 'import %s;' to write %s.name", import->path, import->path, import->path);
        }
        return check_namespace_import(typer, import);
    }

    assert(import->imported_file != NULL);

    // import "fmt"; is deprecated, except for the files the compiler imports itself
    if (!(import->head.flags & AST_FLAG_COMPILER_GENERATED)) {
        AstFile *imported = import->imported_file;
        if (imported->ns) {
            report_error_ast(typer->parser, LABEL_WARNING, (Ast *)import, "import \"%s\"; is deprecated", import->string);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Write 'use %s;' to get all of its names, or 'import %s;' to write %s.name", imported->ns->name, imported->ns->name, imported->ns->name);
        }
    }

    // Go typecheck the imported file
    Typer current_state = *typer;

    // A file with errors still gives its declarations, so the file that imports it doesn't get errors for them too
    check_file(typer, import->imported_file);
    typer_restore_state(typer, current_state);
    typer->enclosing_function_stack = current_state.enclosing_function_stack;
    bool ok;

    // Copy all the declarations from the imported file into the current files scope
    if (import->declarations_imported) return import->declarations_ok;
    ok = import_declarations(typer->parser, import, typer->current_file);
    if (!ok) {
        return false;
    }

    return true;
}

bool check_extern(Typer *typer, AstExtern *ast_extern) {

    // We don't call check_block() as it expects a normal scope, while the extern scope lives at the same level
    typer->inside_extern_block = ast_extern;
    for (int i = 0; i < ast_extern->block->statements.count; i++) {
        Ast *stmt = ((Ast **)ast_extern->block->statements.items)[i];
        bool ok = check_statement(typer, stmt);
        if (!ok) return false;
    }
    typer->inside_extern_block = NULL;
    
    return true;
}

bool check_block(Typer *typer, AstBlock *block) {
    typer->current_scope = block;
    int narrowings_before = typer->narrowings.count;   // Those after an early exit last to the end of the block

    // After an error the other statements are still checked, but not in an instance of a generic, which is checked for
    // each set of type arguments
    bool all_ok = true;
    for (int i = 0; i < block->statements.count; i++) {
        Ast *stmt = ((Ast **)block->statements.items)[i];
        if (typer->generic_depth > 0 && !typer->indexing_unused_generics) {
            if (!check_statement(typer, stmt)) { pop_narrowings(typer, narrowings_before); return false; }
        } else if (!check_statement_and_recover(typer, stmt)) {
            all_ok = false;
            typer->current_scope = block;
        }
        // After 'if x.kind != .v { return ...; }' the rest of the block runs only when x.kind is .v, so it narrows x
        if (stmt->kind == AST_IF) {
            AstIf *ast_if = (AstIf *)stmt;
            if (!ast_if->else_block && ast_if->else_ifs.count == 0 && ast_if->then_block && always_exits((Ast *)ast_if->then_block)) {
                push_narrowings(typer, ast_if->condition, false);
            }
        }
        // After an if that is known while compiling and returns, e.g if c.kind != .binary { return c.text; } of a Code c, the
        // rest doesn't run, and isn't checked nor compiled
        if (stmt->kind == AST_IF && ((AstIf *)stmt)->is_known && ((AstIf *)stmt)->known_block && always_returns((Ast *)((AstIf *)stmt)->known_block)) {
            block->statements.count = i + 1;
            break;
        }
    }
    pop_narrowings(typer, narrowings_before);
    if (!all_ok) return false;
    typer->current_scope = block->parent;

    return true;
}

void dump_scope_recursive(Parser *parser, AstBlock *scope) {
    if (scope == NULL) return;

    printf("---------------------- Scope %d ----------------------\n", scope->scope_number);
    for (int i = 0; i < scope->identifiers.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **) scope->identifiers.items)[i];
        printf("%s: %s\n", ident->name, type_to_str(ident->type));
    }

    dump_scope_recursive(parser, scope->parent);
}

// Deep copies a type that has not been resolved yet. resolve_type() resolves types in place, so every
// instance of a generic struct needs its own copy of the member types written in the generic struct
Type *copy_type(Typer *typer, Type *type) {
    Parser *parser = typer->parser;

    switch (type->kind) {
    case TYPE_NAME: {
        Type *copy = type_alloc(&parser->type_table, sizeof(Type));
        memcpy(copy, type, sizeof(Type));
        return copy;
    }
    case TYPE_GENERIC_INSTANCE: {
        TypeGenericInstance *instance = (TypeGenericInstance *)(type);
        TypeGenericInstance *copy     = type_alloc(&parser->type_table, sizeof(TypeGenericInstance));
        memcpy(copy, instance, sizeof(TypeGenericInstance));

        copy->type_args = da_init(instance->type_args.count, sizeof(Type *));
        for (int i = 0; i < instance->type_args.count; i++) {
            Type *arg = copy_type(typer, ((Type **)instance->type_args.items)[i]);
            if (!arg) return NULL;
            da_append(&copy->type_args, arg);
        }
        return (Type *)(copy);
    }
    case TYPE_STRING: {
        TypeString *copy = ast_allocate(parser, sizeof(TypeString));
        memcpy(copy, type, sizeof(TypeString));
        return (Type *)(copy);
    }
    case TYPE_ANY: {
        TypeAny *copy = ast_allocate(parser, sizeof(TypeAny));
        memcpy(copy, type, sizeof(TypeAny));
        return (Type *)(copy);
    }
    case TYPE_POINTER: {
        TypePointer *copy = type_alloc(&parser->type_table, sizeof(TypePointer));
        memcpy(copy, type, sizeof(TypePointer));

        copy->pointer_to = copy_type(typer, ((TypePointer *)(type))->pointer_to);
        if (!copy->pointer_to) return NULL;
        return (Type *)(copy);
    }
    case TYPE_ARRAY: {
        TypeArray *copy = ast_allocate(parser, sizeof(TypeArray));
        memcpy(copy, type, sizeof(TypeArray));

        copy->elem_type = copy_type(typer, ((TypeArray *)(type))->elem_type);
        if (!copy->elem_type) return NULL;

        copy->struct_defn = generate_struct_for_slice(parser, copy->elem_type);
        return (Type *)(copy);
    }
    case TYPE_FUNCTION: {
        report_error_ast(parser, LABEL_ERROR, (Ast *)(type), "Function types inside generic structs are not yet supported");
        return NULL;
    }
    case TYPE_STRUCT: {
        if (((TypeStruct *)type)->node && ((TypeStruct *)type)->node->is_anonymous) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)(type), "Anonymous structs inside generic structs are not yet supported");
            return NULL;
        }
        return type;
    }
    default:
        // Primitives are never changed when resolved, so they can be shared
        return type;
    }
}

// Returns the struct for an instance of a generic struct e.g List<int>. The first time an instance is seen, a new
// struct is made by copying the members of the generic struct into a scope where the type parameters are bound to the type arguments
TypeStruct *instantiate_generic_struct(Typer *typer, TypeGenericInstance *instance) {
    Parser *parser = typer->parser;

    // The standard collections e.g [..]T is List<T> are looked up in the standard library, even if a file has its own List
    if (instance->is_standard && parser->collections_ns == NULL) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)(instance), "Compiler Error: The standard collections are not loaded");
        return NULL;
    }

    AstIdentifier *ident = NULL;
    if (instance->is_standard) {
        ident = find_namespace_declaration(parser->collections_ns, instance->head.name);
    } else {
        ident = lookup_type_identifier(typer, instance->head.name, (Ast *)instance);
        if (ident == NULL && strchr(instance->head.name, '.')) return NULL; // Reported by lookup_type_identifier
    }
    if (ident == NULL) {
        if (!is_poisoned_name(parser, instance->head.name)) report_error_ast(parser, LABEL_ERROR, (Ast *)(instance), "Unknown type '%s'", instance->head.name);
        hint_code_of_ast(typer, instance->head.name);
        return NULL;
    }

    if (ident->type == NULL || ident->type->kind != TYPE_STRUCT || ((TypeStruct *)ident->type)->node->type_params.count == 0) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)(instance), "'%s' is not a generic struct, so it cannot be given type arguments", instance->head.name);
        return NULL;
    }

    // The name of the generic struct e.g the List of List<int>
    Pos name_end = instance->head.head.start;
    name_end.input_idx += (int)strlen(instance->head.name);
    name_end.col       += (int)strlen(instance->head.name);
    if (!instance->is_standard) index_name_use((Ast *)instance, instance->head.head.start, name_end, ident);

    TypeStruct *generic_type = (TypeStruct *)(ident->type);
    AstStruct  *generic      = generic_type->node;

    if (instance->type_args.count != generic->type_params.count) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)(instance), "Generic struct '%s' takes %d type argument%s, but %d %s given", instance->head.name,
            generic->type_params.count, generic->type_params.count == 1 ? "" : "s",
            instance->type_args.count, instance->type_args.count == 1 ? "was" : "were");
        report_error_ast(parser, LABEL_NOTE, (Ast *)(generic->identifier), "Here is the definition of '%s'", instance->head.name);
        return NULL;
    }

    // Resolve the type arguments where they are written. They are resolved into a new list, so that the type arguments of
    // the instance are left untouched and can be resolved again
    DynamicArray type_args = da_init(instance->type_args.count, sizeof(Type *));
    for (int i = 0; i < instance->type_args.count; i++) {
        Type *arg = ((Type **)instance->type_args.items)[i];

        Type *resolved = resolve_type(typer, arg);
        if (!resolved) return NULL;

        if (resolved->kind == TYPE_VOID) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)(arg), "Type argument cannot be void");
            return NULL;
        }
        if (instance->is_standard && strcmp(instance->head.name, "Optional") == 0 && is_optional_type(resolved)) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)(instance), "An optional of an optional (%s) is not allowed", type_to_str((Type *)instance));
            report_error_ast(parser, LABEL_HINT, NULL, "Use %s, which is empty or has a value", type_to_str(resolved));
            return NULL;
        }

        da_append(&type_args, resolved);
    }

    // The name of the instance e.g "List<int>". Structs are compared by name, so instances with the same name are the same type
    StringBuilder sb = sb_init(32);
    sb_append(&sb, "%s<", instance->head.name);
    for (int i = 0; i < type_args.count; i++) {
        sb_append(&sb, "%s", type_to_str(((Type **)type_args.items)[i]));
        if (i + 1 < type_args.count) {
            sb_append(&sb, ", ");
        }
    }
    sb_append(&sb, ">");
    char *name = sb_to_string(&sb);

    // The key tells instances apart, with the namespaces of the types e.g "List<raylib.Color>"
    StringBuilder key_sb = sb_init(32);
    sb_append(&key_sb, "%s<", type_identity((Type *)generic_type)); // e.g raylib.Pair, or Box#3 of a generic struct of a function
    for (int i = 0; i < type_args.count; i++) {
        sb_append(&key_sb, "%s", type_identity(((Type **)type_args.items)[i]));
        if (i + 1 < type_args.count) sb_append(&key_sb, ", ");
    }
    sb_append(&key_sb, ">");
    char *key = sb_to_string(&key_sb);

    for (int i = 0; i < generic->instances.count; i++) {
        TypeStruct *existing = ((TypeStruct **)generic->instances.items)[i];
        if (strcmp(existing->qualified_name, key) == 0) {
            da_free(&type_args);
            return existing;
        }
    }

    // Make the instance
    AstStruct *node      = ast_allocate(parser, sizeof(AstStruct));
    node->head           = generic->head;
    node->head.flags     = 0;
    node->static_members = make_empty_struct_scope(parser, node);
    node->methods        = make_empty_struct_scope(parser, node);
    node->generic_struct = generic;
    node->type_args      = type_args;
    node->is_union       = generic->is_union;
    node->is_interface   = generic->is_interface;

    TypeStruct *struct_type      = ast_allocate(parser, sizeof(TypeStruct));
    struct_type->head.head       = generic_type->head.head;
    struct_type->head.kind       = TYPE_STRUCT;
    struct_type->head.name       = name;
    struct_type->node            = node;
    struct_type->qualified_name  = key;

    AstIdentifier *struct_ident  = ast_allocate(parser, sizeof(AstIdentifier));
    memcpy(struct_ident, generic->identifier, sizeof(AstIdentifier));
    struct_ident->name           = name;
    struct_ident->type           = (Type *)(struct_type);
    struct_type->identifier      = struct_ident;
    node->identifier             = struct_ident;

    // Scope binding the type parameters to the type arguments. Its parent is the scope of the generic struct, so that other names are looked up from where the generic struct is defined
    AstBlock *params_scope    = ast_allocate(parser, sizeof(AstBlock));
    params_scope->head        = generic->members->head;
    params_scope->kind        = BLOCK_DECLARATIVE;
    params_scope->parent      = generic->members->parent;
    params_scope->statements  = da_init(1, sizeof(Ast *));
    params_scope->identifiers = da_init(generic->type_params.count, sizeof(AstIdentifier *));
    params_scope->enclosing_function = generic->members->enclosing_function;

    for (int i = 0; i < generic->type_params.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)generic->type_params.items)[i];

        AstIdentifier *bound = ast_allocate(parser, sizeof(AstIdentifier));
        memcpy(bound, param, sizeof(AstIdentifier));
        bound->type   = ((Type **)type_args.items)[i];
        bound->flags |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_TYPE_ALIAS;
        da_append(&params_scope->identifiers, bound);
    }

    // Copy the members
    AstBlock *members          = ast_allocate(parser, sizeof(AstBlock));
    members->head              = generic->members->head;
    members->kind              = BLOCK_DECLARATIVE;
    members->parent            = params_scope;
    members->statements        = da_init(1, sizeof(Ast *));
    members->identifiers       = da_init(generic->members->identifiers.count, sizeof(AstIdentifier *));
    members->enclosing_function = generic->members->enclosing_function;
    members->belongs_to_struct = node;
    node->members              = members;

    AstDeclaration *generic_decl = NULL; // Members declared together e.g 'a, b: T' share a declaration
    AstDeclaration *decl         = NULL;
    for (int i = 0; i < generic->members->identifiers.count; i++) {
        AstIdentifier *generic_member = ((AstIdentifier **)generic->members->identifiers.items)[i];

        if (generic_member->decl != generic_decl) {
            generic_decl = generic_member->decl;

            decl = ast_allocate(parser, sizeof(AstDeclaration));
            memcpy(decl, generic_decl, sizeof(AstDeclaration));
            decl->idents = da_init(generic_decl->idents.count, sizeof(AstIdentifier *));
            decl->values = da_init(1, sizeof(AstExpr *));

            // A member like 'count := 0;' gets its type from its default value
            if (generic_decl->type) {
                decl->type = copy_type(typer, generic_decl->type);
                if (!decl->type) return NULL;
            }

            // Checking an expression changes it, so each instance parses the default values again e.g the 0 in 'value: T = 0'
            if (generic_decl->values.count > 0) {
                bool ok = reparse_default_values(parser, generic_decl, members, &decl->values);
                if (!ok) return NULL;
            }
        }

        AstIdentifier *member = ast_allocate(parser, sizeof(AstIdentifier));
        memcpy(member, generic_member, sizeof(AstIdentifier));
        member->decl          = decl;
        member->type          = decl->type;
        member->scope         = members;
        member->member_offset = 0;
        da_append(&decl->idents, member);

        add_identifier_to_scope(parser, members, member);
    }

    // The constants of the struct e.g 'make :: (capacity := 2) -> List<T>' or 'Empty :: List<T>{}'. Each instance parses
    // them again below the scope that binds its type parameters, as checking changes them. They are checked with the instance
    node->static_members->parent = params_scope;
    AstDeclaration *generic_constant = NULL;
    for (int i = 0; i < generic->static_members->identifiers.count; i++) {
        AstIdentifier *constant = ((AstIdentifier **)generic->static_members->identifiers.items)[i];
        if (constant->decl == NULL || constant->decl == generic_constant) continue; // e.g 'A, B :: 1, 2;' is one declaration
        generic_constant = constant->decl;

        AstDeclaration *copy = reparse_struct_constant(parser, generic_constant, members);
        if (!copy) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)(constant), "Compiler Error: Couldn't parse the constant '%s' again for '%s'", constant->name, name);
            return NULL;
        }
    }

    // Add the instance before it is checked, so that members referring to the instance itself e.g 'next: *Node<T>' find it
    da_append(&generic->instances, struct_type);

    Typer saved_state = *typer;
    typer->current_file         = generic->head.file;
    typer->parser->current_file = generic->head.file;

    bool ok = check_struct_defn(typer, node);

    typer_restore_state(typer, saved_state);
    typer->inside_declaration = saved_state.inside_declaration;

    if (!ok) {
        report_error_ast(parser, LABEL_NOTE, (Ast *)(instance), "... while instantiating '%s' here", name);
        return NULL;
    }

    return struct_type;
}

bool is_generic_function(AstFunctionDefn *func_defn) {
    // A function with a Code parameter is like a generic one: checked only in its copy for each call
    return (func_defn->type_params.count > 0 || func_defn->has_code_params) && func_defn->generic_function == NULL;
}

// Appends a type name as something that is valid in an asm symbol e.g Map<string, *int> becomes Map$string$Pint.
// The backend makes the symbol unique if two different names end up the same
void append_mangled_name(StringBuilder *sb, char *name) {
    for (char *c = name; *c != '\0'; c++) {
        if (starts_identifier(*c) || is_digit(*c)) sb_append(sb, "%c", *c);
        else if (*c == '*')                        sb_append(sb, "P");
        else if (*c == '[')                        sb_append(sb, "A");
        else if (*c == '<' || *c == ',')           sb_append(sb, "$");
        else if (*c == '.')                        sb_append(sb, "D");
        else if (*c != ' ' && *c != '>' && *c != ']') sb_append(sb, "_");
    }
}

int type_param_index(DynamicArray type_params, char *name) {
    for (int i = 0; i < type_params.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)type_params.items)[i];
        if (strcmp(param->name, name) == 0) return i;
    }
    return -1;
}

// Returns true if the (unresolved) type mentions the type parameter with the given name
bool type_mentions_name(Type *type, char *name) {
    if (type == NULL) return false;

    switch (type->kind) {
    case TYPE_NAME:     return strcmp(type->name, name) == 0;
    case TYPE_POINTER:  return type_mentions_name(((TypePointer *)type)->pointer_to, name);
    case TYPE_ARRAY:    return type_mentions_name(((TypeArray *)type)->elem_type, name);
    case TYPE_VARIADIC: return type_mentions_name(((TypeVariadic *)type)->type, name);
    case TYPE_GENERIC_INSTANCE: {
        TypeGenericInstance *instance = (TypeGenericInstance *)type;
        for (int i = 0; i < instance->type_args.count; i++) {
            if (type_mentions_name(((Type **)instance->type_args.items)[i], name)) return true;
        }
        return false;
    }
    case TYPE_FUNCTION: {
        AstFunctionDefn *func = ((TypeFunction *)type)->node;
        for (int i = 0; i < func->parameters.count; i++) {
            if (type_mentions_name(((AstIdentifier **)func->parameters.items)[i]->type, name)) return true;
        }
        for (int i = 0; i < func->return_types.count; i++) {
            if (type_mentions_name(((Type **)func->return_types.items)[i], name)) return true;
        }
        return false;
    }
    default:
        return false;
    }
}

bool type_mentions_any_type_param(Type *type, DynamicArray type_params) {
    for (int i = 0; i < type_params.count; i++) {
        if (type_mentions_name(type, ((AstIdentifier **)type_params.items)[i]->name)) return true;
    }
    return false;
}

// A generic function is not checked itself, only its instances are. Here we only check what can be checked without knowing the type arguments
Type *check_generic_function_defn(Typer *typer, AstFunctionDefn *generic) {
    Parser *parser = typer->parser;

    if (generic->is_lambda) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)generic, "Generic functions must be declared as constants e.g max :: <T>(a, b: T) -> T {...}");
        return NULL;
    }

    for (int i = 0; i < generic->type_params.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)generic->type_params.items)[i];

        AstIdentifier *existing = lookup_from_scope(parser, generic->body->parent, param->name);
        // Only a type of its own file or namespace: a type of the program named like a type parameter of the standard
        // library, e.g a struct V and the V of Map<K, V>, is another name in another place
        AstFile *own = generic->head.head.file;
        AstFile *of_existing = existing ? existing->head.file : NULL;
        bool nearby = of_existing == own || (own && of_existing && own->ns && own->ns == of_existing->ns);
        if (existing && nearby && (existing->flags & (IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_NAME_OF_ENUM))) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)param, "Type parameter '%s' shadows the type '%s'", param->name, existing->name);
            report_error_ast(parser, LABEL_NOTE, (Ast *)existing, "Here is the declaration of '%s'", existing->name);
            return NULL;
        }

        // A type parameter that no parameter uses, e.g the T of 'zero :: <T>() -> T', is given at the call: zero<int>()
    }

    if (generic->is_method) {
        bool ok = register_generic_method(typer, generic);
        if (!ok) return NULL;
    }

    TypeFunction *func_type    = ast_allocate(parser, sizeof(TypeFunction));
    func_type->head.head.kind  = AST_TYPE;
    func_type->head.head.start = generic->head.head.start;
    func_type->head.head.end   = generic->head.head.end;
    func_type->head.kind       = TYPE_FUNCTION;
    func_type->head.size       = 8;
    func_type->node            = generic;

    generic->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    generic->head.type = (Type *) func_type;

    return (Type *) func_type;
}

PrimitiveKind canonical_primitive_kind(PrimitiveKind kind) {
    switch (kind) {
    case PRIMITIVE_UINT:  return PRIMITIVE_U32;
    case PRIMITIVE_INT:   return PRIMITIVE_I32;
    case PRIMITIVE_FLOAT: return PRIMITIVE_F32;
    case PRIMITIVE_CHAR:  return PRIMITIVE_U8;
    default:              return kind;
    }
}

// Strict type equality used when inferring type parameters. Unlike types_are_equal(), nothing converts implicitly, but aliases like int and i32 are the same type
bool types_are_identical(Type *a, Type *b) {
    if (is_primitive_type(a->kind) && is_primitive_type(b->kind)) {
        return canonical_primitive_kind(((TypePrimitive *)a)->kind) == canonical_primitive_kind(((TypePrimitive *)b)->kind);
    }
    if (a->kind != b->kind) return false;

    switch (a->kind) {
    case TYPE_POINTER:
        return types_are_identical(((TypePointer *)a)->pointer_to, ((TypePointer *)b)->pointer_to);
    case TYPE_ARRAY: {
        TypeArray *array_a = (TypeArray *)a;
        TypeArray *array_b = (TypeArray *)b;
        if (array_a->array_kind != array_b->array_kind) return false;
        if (array_a->array_kind == ARRAY_FIXED && array_a->capacity != array_b->capacity) return false;
        return types_are_identical(array_a->elem_type, array_b->elem_type);
    }
    case TYPE_STRING:
    case TYPE_ANY:
        return true;
    default:
        return strcmp(type_identity(a), type_identity(b)) == 0;
    }
}

typedef enum BindingKind {
    BINDING_NONE,
    BINDING_TYPED,
    BINDING_UNTYPED_INT,   // Only bound by untyped integer literals so far
    BINDING_UNTYPED_FLOAT, // Only bound by untyped literals with atleast one float literal so far
} BindingKind;

typedef struct TypeBinding {
    Type       *type;
    BindingKind kind;
    Ast        *source; // The argument that gave the binding its type
} TypeBinding;

bool bind_type_param(Typer *typer, AstFunctionDefn *generic, TypeBinding *binding, AstIdentifier *type_param, Type *type, AstExpr *arg, AstIdentifier *param) {
    BindingKind kind = BINDING_TYPED;
    if (is_untyped_type(type)) {
        kind = BINDING_UNTYPED_INT;
    } else if (arg->head.kind == AST_LITERAL && ((AstLiteral *)arg)->kind == LITERAL_FLOAT && arg->type == type) {
        kind = BINDING_UNTYPED_FLOAT;
    }

    if (binding->kind == BINDING_NONE) {
        binding->type   = type;
        binding->kind   = kind;
        binding->source = (Ast *)arg;
        return true;
    }

    if (binding->kind == BINDING_TYPED && kind == BINDING_TYPED) {
        // A T or null fits a ?T, e.g "x" for the value of add on a [..]?string. The other way around, T becomes the optional
        if (is_optional_type(binding->type) && !is_optional_type(type) && (is_null_type(type) || types_are_identical(optional_inner_type(binding->type), type))) {
            return true;
        }
        if (is_optional_type(type) && !is_optional_type(binding->type) && (is_null_type(binding->type) || types_are_identical(optional_inner_type(type), binding->type))) {
            binding->type   = type;
            binding->source = (Ast *)arg;
            return true;
        }
        // A pointer to a value of a type that is the interface T got, e.g &c for the add of a [..]Shape
        if (is_interface_type(binding->type) && !is_interface_type(type) && types_are_equal(binding->type, type)) {
            return true;
        }
        if (!types_are_identical(binding->type, type)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arg, "Conflicting types for type parameter '%s' of '%s'. This argument to '%s' is of type %s, but an earlier argument made '%s' of type %s",
                type_param->name, generic->identifier->name, param->name, text_bold(type_to_str(type)), type_param->name, text_bold(type_to_str(binding->type)));
            report_error_ast(typer->parser, LABEL_NOTE, binding->source, "Here '%s' got the type %s", type_param->name, type_to_str(binding->type));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Types are not widened when inferring type parameters. Cast the arguments to the same type e.g x as %s", type_to_str(binding->type));
            return false;
        }
        return true;
    }

    // A typed argument decides the type over untyped literals. Between untyped literals a float wins over an integer e.g max(1, 2.5)
    if (kind == BINDING_TYPED || (binding->kind == BINDING_UNTYPED_INT && kind == BINDING_UNTYPED_FLOAT)) {
        binding->type   = type;
        binding->kind   = kind;
        binding->source = (Ast *)arg;
    }
    return true;
}

// Infers the type parameters of a generic function by matching the type of a parameter as written e.g *Map<K, V>, against the type of an argument e.g *Map<int, string>
bool unify_types(Typer *typer, AstFunctionDefn *generic, TypeBinding *bindings, Type *param_type, Type *arg_type, AstExpr *arg, AstIdentifier *param) {
    switch (param_type->kind) {
    case TYPE_NAME: {
        int index = type_param_index(generic->type_params, param_type->name);
        if (index == -1) return true; // Not a type parameter

        AstIdentifier *type_param = ((AstIdentifier **)generic->type_params.items)[index];

        // A fixed array is passed as a slice, so a parameter 'value: T' given a [3]int has T = []int
        if (param && param->type == param_type && arg_type->kind == TYPE_ARRAY && ((TypeArray *)arg_type)->array_kind == ARRAY_FIXED) {
            arg_type = (Type *)generate_slice_of(typer->parser, ((TypeArray *)arg_type)->elem_type);
        }
        return bind_type_param(typer, generic, &bindings[index], type_param, arg_type, arg, param);
    }
    case TYPE_POINTER: {
        if (arg_type->kind != TYPE_POINTER) return true; // The mismatch is reported when checking the arguments of the instance
        Type *pointer_to = ((TypePointer *)arg_type)->pointer_to;
        if (pointer_to->kind == TYPE_VOID) return true;  // e.g null
        return unify_types(typer, generic, bindings, ((TypePointer *)param_type)->pointer_to, pointer_to, arg, param);
    }
    case TYPE_ARRAY: {
        if (arg_type->kind != TYPE_ARRAY) return true;
        return unify_types(typer, generic, bindings, ((TypeArray *)param_type)->elem_type, ((TypeArray *)arg_type)->elem_type, arg, param);
    }
    case TYPE_VARIADIC: {
        return unify_types(typer, generic, bindings, ((TypeVariadic *)param_type)->type, arg_type, arg, param);
    }
    case TYPE_FUNCTION: {
        // e.g a parameter 'f: (T) -> U' given a function '(x: int) -> string' has T = int and U = string
        if (arg_type->kind != TYPE_FUNCTION) return true;
        AstFunctionDefn *wanted = ((TypeFunction *)param_type)->node;
        AstFunctionDefn *given  = ((TypeFunction *)arg_type)->node;
        if (wanted->parameters.count != given->parameters.count || wanted->return_types.count != given->return_types.count) return true;

        for (int i = 0; i < wanted->parameters.count; i++) {
            Type *wanted_param = ((AstIdentifier **)wanted->parameters.items)[i]->type;
            Type *given_param  = ((AstIdentifier **)given->parameters.items)[i]->type;
            if (!wanted_param || !given_param) continue;
            if (!unify_types(typer, generic, bindings, wanted_param, given_param, arg, param)) return false;
        }
        for (int i = 0; i < wanted->return_types.count; i++) {
            Type *wanted_return = ((Type **)wanted->return_types.items)[i];
            Type *given_return  = ((Type **)given->return_types.items)[i];
            if (!unify_types(typer, generic, bindings, wanted_return, given_return, arg, param)) return false;
        }
        return true;
    }
    case TYPE_GENERIC_INSTANCE: {
        // A T (or null) given for a ?T gives the type of T, e.g 5 for x: ?T
        TypeGenericInstance *wanted = (TypeGenericInstance *)param_type;
        if (wanted->is_standard && strcmp(param_type->name, "Optional") == 0 && wanted->type_args.count == 1 && !is_optional_type(arg_type)) {
            if (is_null_type(arg_type)) return true;
            return unify_types(typer, generic, bindings, ((Type **)wanted->type_args.items)[0], arg_type, arg, param);
        }

        if (arg_type->kind != TYPE_STRUCT) return true;

        AstStruct *instance = ((TypeStruct *)arg_type)->node;
        if (instance->generic_struct == NULL || strcmp(instance->generic_struct->identifier->name, param_type->name) != 0) return true;

        TypeGenericInstance *param_instance = (TypeGenericInstance *)param_type;
        if (param_instance->type_args.count != instance->type_args.count) return true;

        for (int i = 0; i < param_instance->type_args.count; i++) {
            Type *param_arg = ((Type **)param_instance->type_args.items)[i];
            Type *given_arg = ((Type **)instance->type_args.items)[i];
            bool ok = unify_types(typer, generic, bindings, param_arg, given_arg, arg, param);
            if (!ok) return false;
        }
        return true;
    }
    default:
        return true;
    }
}

// Returns true if values of the struct can be compared member by member with ==. Otherwise 'bad_member' is set to the member that cannot be compared
bool struct_is_comparable(TypeStruct *struct_type, AstIdentifier **bad_member) {
    DynamicArray members = struct_type->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        if (member->flags & IDENTIFIER_IS_CONSTANT) continue;

        switch (member->type->kind) {
        case TYPE_BOOL:
        case TYPE_INTEGER:
        case TYPE_FLOAT:
        case TYPE_ENUM:
        case TYPE_POINTER:
        case TYPE_STRING:
            break;
        case TYPE_STRUCT: {
            AstIdentifier *inner = NULL;
            if (!struct_is_comparable((TypeStruct *)member->type, &inner)) {
                *bad_member = member;
                return false;
            }
            break;
        }
        default:
            *bad_member = member;
            return false;
        }
    }
    return true;
}

// Returns the struct that holds the methods of a type. Primitive types and enums don't have members, so they get a struct without
// members just to hold their methods e.g 'hash :: method (x: int) -> u64'. Returns NULL for types that cannot have methods
TypeStruct *method_holder_of(Typer *typer, Type *type) {
    // A newtype has methods of its own, not those of the type it is made of. A newtype of a struct has them on its struct
    if (type->newtype && type->kind != TYPE_STRUCT) {
        Type *declared = type->newtype->type ? type->newtype->type : type; // The one that the declaration made, which keeps them
        if (declared->newtype_methods == NULL) {
            declared->newtype_methods = generate_empty_struct_type(typer->parser, type->newtype->name);
        }
        return declared->newtype_methods;
    }
    switch (type->kind) {
    case TYPE_STRUCT: return (TypeStruct *)type;
    case TYPE_STRING: {
        if (typer->type_string == NULL) {
            if (!resolve_type(typer, type)) return NULL;
        }
        return typer->type_string ? typer->type_string->struct_defn : ((TypeString *)type)->struct_defn;
    }
    case TYPE_BOOL:
    case TYPE_INTEGER:
    case TYPE_FLOAT: {
        PrimitiveKind kind = canonical_primitive_kind(((TypePrimitive *)type)->kind);
        if (kind == PRIMITIVE_UNTYPED_INT || kind == PRIMITIVE_UNTYPED_FLOAT || kind == PRIMITIVE_VOID) return NULL;

        if (typer->primitive_method_holders[kind] == NULL) {
            typer->primitive_method_holders[kind] = generate_empty_struct_type(typer->parser, primitive_types[kind].name);
        }
        return typer->primitive_method_holders[kind];
    }
    case TYPE_ENUM: {
        TypeEnum *enum_type = (TypeEnum *)type;
        if (enum_type->method_holder == NULL) {
            enum_type->method_holder = generate_empty_struct_type(typer->parser, enum_type->identifier->name);
        }
        return enum_type->method_holder;
    }
    case TYPE_ARRAY:
    case TYPE_VARIADIC: {
        // One holder for the methods of all slices: they are generic methods on []T, made for each T where they are called
        if (typer->slice_method_holder == NULL) {
            typer->slice_method_holder = generate_empty_struct_type(typer->parser, "[]T");
        }
        return typer->slice_method_holder;
    }
    case TYPE_ANY: {
        if (typer->any_method_holder == NULL) {
            typer->any_method_holder = generate_empty_struct_type(typer->parser, "any");
        }
        return typer->any_method_holder;
    }
    default:
        return NULL;
    }
}

// Adds a method to the methods of its receiver struct, so that it can be called as x.method(...)
bool register_method(Typer *typer, AstFunctionDefn *method, TypeStruct *receiver_struct) {
    if (method->is_registered_method) return true;

    Parser        *parser = typer->parser;
    AstIdentifier *ident  = method->identifier;

    AstIdentifier *member = get_struct_member(receiver_struct->node, ident->name);
    if (member) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "Method '%s' has the same name as a member of '%s'", ident->name, receiver_struct->head.name);
        report_error_ast(parser, LABEL_NOTE, (Ast *)member, "Here is the member '%s'", member->name);
        return false;
    }

    ident->flags |= IDENTIFIER_IS_STRUCT_MEMBER | IDENTIFIER_IS_STRUCT_METHOD;
    AstIdentifier *existing = add_identifier_to_scope(parser, receiver_struct->node->methods, ident);
    if (existing != NULL && is_prelude_identifier(typer, ident) && !is_prelude_identifier(typer, existing)) {
        // The prelude's method keeps the name, e.g has of enum flags, and the error is at the other one, which was
        // registered first. Else the prelude would call the other one, where it isn't seen
        ident->member_index = existing->member_index;
        replace_in_scope(receiver_struct->node->methods, existing, ident);
        report_error_ast(parser, LABEL_ERROR, (Ast *)existing, "The prelude already has the method '%s' on '%s'", ident->name, receiver_struct->head.name);
        report_error_ast(parser, LABEL_NOTE, (Ast *)ident, "Here is the prelude's method. Give yours another name");
        existing = NULL;
    }
    else if (existing != NULL && is_prelude_identifier(typer, existing) && !is_prelude_identifier(typer, ident)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "The prelude already has the method '%s' on '%s'", ident->name, receiver_struct->head.name);
        report_error_ast(parser, LABEL_NOTE, (Ast *)existing, "Here is the prelude's method. Give yours another name");
        return false;
    }
    if (existing != NULL) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "Redeclaration of method '%s' on '%s'", ident->name, receiver_struct->head.name);
        report_error_ast(parser, LABEL_NOTE, (Ast *)existing, "Here is the previous declaration");
        return false;
    }

    method->receiver             = ((AstIdentifier **)method->parameters.items)[0];
    method->receiver_struct      = receiver_struct;
    method->is_registered_method = true;
    return true;
}

// A generic method on a slice e.g 'sort :: method <T>(xs: []T)'. Slices, fixed arrays and collections (structs with elements()) can
// call it as xs.sort(), which is the call sort(xs) of the generic function. See slice_method_call()
bool register_slice_method(Typer *typer, AstFunctionDefn *generic) {
    Parser        *parser   = typer->parser;
    AstIdentifier *receiver = ((AstIdentifier **)generic->parameters.items)[0];
    Type          *elem     = ((TypeArray *)receiver->type)->elem_type;

    int index = elem->kind == TYPE_NAME ? type_param_index(generic->type_params, elem->name) : -1;
    if (index == -1) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)receiver->type, "The receiver of a method on slices must be []T, where T is a type parameter of the method");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g sort :: method <T>(xs: []T), or map :: method <T, U>(xs: []T, f: (T) -> U) -> [..]U");
        return false;
    }

    // Added to the methods of slices, like a generic method of a struct that isn't generic: an instance is a plain function
    TypeStruct *holder = method_holder_of(typer, receiver->type);
    generic->method_struct = holder;
    return register_method(typer, generic, holder);
}

// The method of slices of the name, or NULL
AstFunctionDefn *find_slice_method(Typer *typer, const char *name) {
    if (typer->slice_method_holder == NULL) return NULL;
    AstIdentifier *ident = get_struct_method(typer->slice_method_holder->node, (char *)name);
    if (ident == NULL || ident->type == NULL || ident->type->kind != TYPE_FUNCTION) return NULL;
    return ((TypeFunction *)ident->type)->node;
}

// A generic method e.g 'set :: method <K, V>(m: *Map<K, V>, key: K, value: V)' is added to the methods of the generic struct.
// Its receiver must be the generic struct with exactly the type parameters of the method as type arguments
bool register_generic_method(Typer *typer, AstFunctionDefn *generic) {
    if (generic->is_registered_method) return true;

    Parser        *parser   = typer->parser;
    AstIdentifier *receiver = ((AstIdentifier **)generic->parameters.items)[0];

    Type *receiver_type = receiver->type;
    if (receiver_type && receiver_type->kind == TYPE_POINTER) {
        receiver_type = ((TypePointer *)receiver_type)->pointer_to;
    }

    // A method of every enum flags, of 'extend enumflags F { ... }'
    if (generic->extend_of && generic->extend_of->is_flags) {
        if (typer->flags_method_holder == NULL) typer->flags_method_holder = generate_empty_struct_type(parser, "enumflags");
        generic->method_struct = typer->flags_method_holder;
        return register_method(typer, generic, typer->flags_method_holder);
    }

    // A method on []T, e.g 'sort :: method <T>(xs: []T)'
    if (receiver_type && receiver_type == receiver->type && receiver_type->kind == TYPE_ARRAY && ((TypeArray *)receiver_type)->array_kind == ARRAY_SLICE) {
        return register_slice_method(typer, generic);
    }

    // A method with type parameters of its own on a struct that isn't generic e.g 'choice :: method <T>(r: *Random, xs: []T) -> T'
    if (receiver_type && receiver_type->kind == TYPE_NAME) {
        AstIdentifier *struct_ident = lookup_from_scope(parser, generic->body->parent, receiver_type->name);
        if (struct_ident && struct_ident->type && struct_ident->type->kind == TYPE_STRUCT && ((TypeStruct *)struct_ident->type)->node->type_params.count == 0) {
            TypeStruct *struct_type = (TypeStruct *)struct_ident->type;
            generic->method_struct = struct_type;
            return register_method(typer, generic, struct_type);
        }
    }

    // A method with type parameters of its own on any e.g 'to :: method <T>(v: any) -> T, bool'
    if (receiver_type && receiver_type->kind == TYPE_ANY) {
        TypeStruct *holder = method_holder_of(typer, receiver_type);
        generic->method_struct = holder;
        return register_method(typer, generic, holder);
    }

    if (receiver_type == NULL || receiver_type->kind != TYPE_GENERIC_INSTANCE) {
        report_error_ast(parser, LABEL_ERROR, receiver_type ? (Ast *)receiver_type : (Ast *)receiver, "The receiver of a generic method must be a slice []T, a struct or a generic struct, with the type parameters of the method as its type arguments");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g set :: method <K, V>(m: *Map<K, V>, key: K, value: V)");
        return false;
    }

    TypeGenericInstance *instance = (TypeGenericInstance *)receiver_type;

    AstIdentifier *struct_ident = lookup_from_scope(parser, generic->body->parent, instance->head.name);
    if (struct_ident == NULL) {
        if (!is_poisoned_name(parser, instance->head.name)) report_error_ast(parser, LABEL_ERROR, (Ast *)instance, "Unknown type '%s'", instance->head.name);
        return false;
    }
    if (struct_ident->type == NULL || struct_ident->type->kind != TYPE_STRUCT || ((TypeStruct *)struct_ident->type)->node->type_params.count == 0) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)instance, "'%s' is not a generic struct, so it cannot be given type arguments", instance->head.name);
        return false;
    }

    TypeStruct *generic_struct = (TypeStruct *)struct_ident->type;
    if (instance->type_args.count != generic_struct->node->type_params.count) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)instance, "Generic struct '%s' takes %d type argument%s, but %d %s given", instance->head.name,
            generic_struct->node->type_params.count, generic_struct->node->type_params.count == 1 ? "" : "s",
            instance->type_args.count, instance->type_args.count == 1 ? "was" : "were");
        return false;
    }

    // Each type argument of the receiver is a different type parameter of the method, as methods apply to every instance of the struct
    bool *used = calloc(generic->type_params.count, sizeof(bool));
    for (int i = 0; i < instance->type_args.count; i++) {
        Type *arg = ((Type **)instance->type_args.items)[i];

        int index = arg->kind == TYPE_NAME ? type_param_index(generic->type_params, arg->name) : -1;
        if (index == -1) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)arg, "Type argument '%s' of the receiver must be one of the type parameters of the method '%s'", type_to_str(arg), generic->identifier->name);
            report_error_ast(parser, LABEL_HINT, NULL, "A method applies to every instance of '%s', so it cannot be specialized for some type arguments (no partial specialization)", instance->head.name);
            return false;
        }
        if (used[index]) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)arg, "Type parameter '%s' is used more than once as a type argument of the receiver", arg->name);
            report_error_ast(parser, LABEL_HINT, NULL, "A method applies to every instance of '%s', so each type argument of the receiver must be a different type parameter", instance->head.name);
            return false;
        }
        used[index] = true;
    }
    // Type parameters that are not type arguments of the receiver belong to the method itself e.g the U of
    // 'map :: method <T, U>(xs: List<T>, f: (T) -> U) -> List<U>'. Its instances are then plain functions, like those of a
    // generic method of a struct that isn't generic, as one instance of List<int> can have many instances of map
    bool has_own_type_params = false;
    for (int i = 0; i < generic->type_params.count; i++) {
        if (!used[i]) has_own_type_params = true;
    }
    free(used);
    if (has_own_type_params) generic->method_struct = generic_struct;

    return register_method(typer, generic, generic_struct);
}

// The declaration of the type that a receiver names: e.g Vector3, in the scope of the file (also from 'use raylib;'), or
// raylib.Vector3 of an imported namespace, or of any namespace by its full name. NULL when it isn't known
static AstIdentifier *receiver_type_identifier(Typer *typer, AstFile *file, char *name) {
    char *dot = strrchr(name, '.');
    if (dot == NULL) return lookup_from_scope(typer->parser, file->scope, name);

    size_t prefix_length = dot - name;   // Not strndup, which MinGW doesn't have
    char  *prefix = malloc(prefix_length + 1);
    memcpy(prefix, name, prefix_length);
    prefix[prefix_length] = '\0';
    Namespace *ns = NULL;
    AstIdentifier *ns_ident = strchr(prefix, '.') ? NULL : lookup_from_scope(typer->parser, file->scope, prefix);
    if (ns_ident && (ns_ident->flags & IDENTIFIER_IS_NAMESPACE)) ns = ns_ident->ns;   // e.g import math as m; ... m.Vec2
    if (ns == NULL) ns = find_namespace(typer->parser, prefix);                      // e.g game.render.Vec2
    free(prefix);
    if (ns == NULL) return NULL;

    AstIdentifier *ident = find_namespace_declaration(ns, dot + 1);
    if (ident && (ident->flags & IDENTIFIER_IS_PRIVATE) && ns != file->ns) return NULL;   // Reported when it is checked
    return ident;
}

// Adds the methods declared at the top-level of a file to their receiver structs before anything is checked, so that methods can
// be called before they are declared. Methods on other receivers than a struct name, like *List<int>, are added when they are checked
bool register_method_early(Typer *typer, AstFile *file, AstDeclaration *decl) {
    for (int j = 0; j < decl->values.count; j++) {
        AstExpr *value = ((AstExpr **)decl->values.items)[j];
        if (value->head.kind != AST_FUNCTION_DEFN) continue;

        AstFunctionDefn *method = (AstFunctionDefn *)value;
        if (!method->is_method || method->is_extern || method->parameters.count == 0) continue;

        if (is_generic_function(method)) {
            bool ok = register_generic_method(typer, method);
            if (!ok) return false;
            continue;
        }

        AstIdentifier *receiver = ((AstIdentifier **)method->parameters.items)[0];
        Type *receiver_type = receiver->type;
        if (receiver_type && receiver_type->kind == TYPE_POINTER) {
            receiver_type = ((TypePointer *)receiver_type)->pointer_to;
        }
        if (receiver_type == NULL) continue;

        // Methods on primitive types e.g 'hash :: method (x: int) -> u64'
        if (receiver_type->kind == TYPE_BOOL || receiver_type->kind == TYPE_INTEGER || receiver_type->kind == TYPE_FLOAT || receiver_type->kind == TYPE_ANY) {
            TypeStruct *holder = method_holder_of(typer, receiver_type);
            if (holder == NULL) continue;

            bool ok = register_method(typer, method, holder);
            if (!ok) return false;
            continue;
        }

        if (receiver_type->kind != TYPE_NAME) continue;

        AstIdentifier *type_ident = receiver_type_identifier(typer, file, receiver_type->name);
        // A newtype that isn't resolved yet gets the method when it is (check_type_alias), so its methods can be called above
        // where they are declared, like those of a struct. It can't be resolved now, e.g string isn't before the prelude is
        if (type_ident && type_ident->decl && (type_ident->decl->flags & DECLARATION_NEWTYPE) && !(type_ident->flags & IDENTIFIER_IS_RESOLVED)) {
            if (typer->pending_newtype_methods.capacity == 0) typer->pending_newtype_methods = da_init(8, sizeof(PendingNewtypeMethod));
            PendingNewtypeMethod pending = {type_ident, file, decl};
            da_append(&typer->pending_newtype_methods, pending);
            continue;
        }
        if (type_ident == NULL || type_ident->type == NULL) continue;

        TypeStruct *holder = NULL;
        if ((type_ident->flags & IDENTIFIER_IS_NAME_OF_STRUCT) && type_ident->type->kind == TYPE_STRUCT) {
            if (((TypeStruct *)type_ident->type)->node->type_params.count > 0) continue; // Reported as missing type arguments when checked
            holder = (TypeStruct *)type_ident->type;
        }
        else if ((type_ident->flags & IDENTIFIER_IS_NAME_OF_ENUM) && type_ident->type->kind == TYPE_ENUM) {
            holder = method_holder_of(typer, type_ident->type);
        }
        else if (type_ident->decl && (type_ident->decl->flags & DECLARATION_NEWTYPE) && type_ident->type->newtype) {
            holder = method_holder_of(typer, type_ident->type);
        }
        if (holder == NULL) continue;

        bool ok = register_method(typer, method, holder);
        if (!ok) return false;
    }
    return true;
}

// A method that can't be registered is poisoned, and the others are still registered
static bool register_method_or_poison(Typer *typer, AstFile *file, AstDeclaration *decl) {
    TyperState state = save_typer_state(typer);
    if (register_method_early(typer, file, decl)) return true;
    restore_typer_state(typer, &state);
    poison_declaration(typer->parser, decl);
    for (int i = 0; i < decl->idents.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
        if (typer->parser->poisoned_names.capacity == 0) typer->parser->poisoned_names = da_init(16, sizeof(char *));
        da_append(&typer->parser->poisoned_names, ident->name); // e.g 'm.size()' of a method size that has an error
    }
    return false;
}

// A method of an interface with a body, which is made for each type that implements the interface (given_method)
static bool is_given_method_declaration(AstDeclaration *decl) {
    if (decl->values.count != 1) return false;
    AstExpr *value = ((AstExpr **)decl->values.items)[0];
    return value->head.kind == AST_FUNCTION_DEFN && ((AstFunctionDefn *)value)->is_given_method;
}

// The generic interface a type of an @implements(...) names, found by its name, e.g Sequence of Sequence<T>, or NULL
static AstStruct *named_interface(Typer *typer, AstFile *file, Type *type) {
    if (type == NULL || (type->kind != TYPE_NAME && type->kind != TYPE_GENERIC_INSTANCE) || type->name == NULL) return NULL;
    AstIdentifier *ident = NULL;
    const char *dot = strrchr(type->name, '.');
    if (dot) {
        char *ns_name = malloc(dot - type->name + 1);   // Not strndup, which MinGW doesn't have
        memcpy(ns_name, type->name, dot - type->name);
        ns_name[dot - type->name] = '\0';
        Namespace *ns = find_namespace(typer->parser, ns_name);
        if (ns) ident = find_namespace_declaration(ns, (char *)dot + 1);
    } else {
        ident = lookup_from_scope(typer->parser, file->scope, type->name);
        // The collections of the prelude, which a file of the prelude below them, e.g slices.sd, names too
        Namespace *collections = ident ? NULL : find_namespace(typer->parser, "collections");
        if (collections) ident = find_namespace_declaration(collections, type->name);
    }
    if (ident == NULL || ident->type == NULL || ident->type->kind != TYPE_STRUCT) return NULL;
    AstStruct *node = ((TypeStruct *)ident->type)->node;
    return node->is_interface ? node : NULL;
}

// The interfaces an @implements(...) names and those they implement in turn, the more specific first
static void collect_named_interfaces(Typer *typer, AstFile *file, int token_index, AstBlock *scope, DynamicArray *out) {
    DynamicArray types = da_init(2, sizeof(Type *));
    if (!reparse_type_list(typer->parser, token_index, scope, file, &types)) return;
    int first = out->count;
    for (int i = 0; i < types.count; i++) {
        AstStruct *iface = named_interface(typer, file, ((Type **)types.items)[i]);
        if (iface == NULL) continue;
        bool seen = false;
        for (int j = 0; j < out->count; j++) if (((AstStruct **)out->items)[j] == iface) seen = true;
        if (seen) continue;
        da_append(out, iface);
    }
    int count = out->count;
    for (int i = first; i < count; i++) {   // Only the new ones, so it ends
        AstStruct *iface = ((AstStruct **)out->items)[i];
        if (iface->implements_token_index) collect_named_interfaces(typer, iface->head.file, iface->implements_token_index, iface->head.file->scope, out);
    }
}

// @implements(Sequence<T>) extend []T { ... }: slices get the methods with a body of the interfaces, as methods of
// slices, e.g contains of Iterable is made 'contains :: method <T>(self: []T, value: T)'. A slice method of the same name
// that is declared already wins. The type parameter of the block has the name of the interface's, e.g T
static bool register_slice_interfaces(Typer *typer, AstFile *file) {
    bool ok = true;
    for (int e = 0; e < typer->parser->implementing_extends.count; e++) {
        AstExtend *extend = ((AstExtend **)typer->parser->implementing_extends.items)[e];
        if (!extend->is_slice || extend->file != file) continue;

        DynamicArray interfaces = da_init(2, sizeof(AstStruct *));
        collect_named_interfaces(typer, file, extend->implements_token_index, file->scope, &interfaces);
        AstIdentifier *param = ((AstIdentifier **)extend->type_params.items)[0];

        for (int i = 0; i < interfaces.count; i++) {
            AstStruct *iface = ((AstStruct **)interfaces.items)[i];
            if (iface->type_params.count != 1) {
                report_error_range(typer->parser, extend->implements_at.start, extend->implements_at.end, "Slices implement interfaces with one type parameter, the type of the elements, and %s has %d", iface->identifier->name, iface->type_params.count);
                ok = false;
                continue;
            }
            AstIdentifier *own = ((AstIdentifier **)iface->type_params.items)[0];
            if (strcmp(own->name, param->name) != 0) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)param, "The type of the elements is named %s in %s, so it is written extend []%s", own->name, iface->identifier->name, own->name);
                ok = false;
                continue;
            }
            for (int j = 0; j < iface->inside_methods.count; j++) {
                AstDeclaration *decl = ((AstDeclaration **)iface->inside_methods.items)[j];
                if (!is_given_method_declaration(decl)) continue;
                AstFunctionDefn *given = ((AstFunctionDefn **)decl->values.items)[0];
                if (find_slice_method(typer, given->identifier->name)) continue;

                // Parsed again as a method of the extend block, with self: []T instead of *Self
                AstStruct *saved_struct = given->self_struct;
                given->self_struct = NULL;
                given->extend_of   = extend;
                AstFunctionDefn *variant = reparse_generic_function(typer->parser, given, given->body->parent);
                given->self_struct = saved_struct;
                given->extend_of   = NULL;
                if (!variant) { ok = false; continue; }

                AstIdentifier *ident = ast_allocate(typer->parser, sizeof(AstIdentifier));
                memcpy(ident, given->identifier, sizeof(AstIdentifier));
                ident->type = variant->identifier ? variant->identifier->type : NULL;
                variant->identifier = ident;
                variant->is_lambda  = given->is_lambda;
                if (!register_generic_method(typer, variant)) ok = false;
            }
        }
        da_free(&interfaces);
    }
    return ok;
}

// The @static function of a type that isn't a struct, e.g zero of int in int.zero(). NULL if it has none of that name
static AstFunctionDefn *find_type_static(Typer *typer, Type *type, char *name) {
    DynamicArray *statics = &typer->parser->type_statics;
    for (int i = 0; i < statics->count; i++) {
        AstFunctionDefn *func = ((AstFunctionDefn **)statics->items)[i];
        if (strcmp(func->identifier->name, name) != 0) continue;
        Type *target = func->static_target;
        if (target == type || (type->kind != TYPE_ENUM && target->kind == type->kind && strcmp(type_to_str(target), type_to_str(type)) == 0)) return func;
    }
    return NULL;
}

// A @static function of an extend block, e.g 'extend Point { @static origin :: () -> Point {...} }', is added to the
// static members of the type, so it is called as Point.origin(), where the file of the extend block is seen
static bool register_extend_static(Typer *typer, AstFile *file, AstFunctionDefn *func) {
    // Of every enum, of 'extend enum E { ... }', e.g Color.names
    if (func->static_of->is_enum) {
        DynamicArray *statics = &typer->parser->enum_statics;
        if (statics->capacity == 0) *statics = da_init(8, sizeof(AstFunctionDefn *));
        for (int i = 0; i < statics->count; i++) {
            AstFunctionDefn *other = ((AstFunctionDefn **)statics->items)[i];
            if (strcmp(other->identifier->name, func->identifier->name) == 0) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func->identifier, "Every enum already has a static function '%s'", func->identifier->name);
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)other->identifier, "Here it is");
                func->identifier->flags |= IDENTIFIER_IS_POISONED;
                return false;
            }
        }
        da_append(statics, func);
        return true;
    }

    Type *target = func->static_target;
    AstIdentifier *type_ident = target && target->kind == TYPE_NAME ? receiver_type_identifier(typer, file, target->name) : NULL;
    AstStruct *node = type_ident && type_ident->type && type_ident->type->kind == TYPE_STRUCT ? ((TypeStruct *)type_ident->type)->node : NULL;
    Type *target_name = target;
    if (target && target->kind == TYPE_GENERIC_INSTANCE) {
        target_name = target;   // e.g List<T>: of the generic struct List
        AstIdentifier *generic_ident = receiver_type_identifier(typer, file, target->name);
        type_ident = generic_ident;
        node = type_ident && type_ident->type && type_ident->type->kind == TYPE_STRUCT ? ((TypeStruct *)type_ident->type)->node : NULL;
        if (node && node->type_params.count != func->static_of->type_params.count) node = NULL;
    }
    int block_params = func->static_of->type_params.count;

    // Of a type that isn't a struct, e.g 'extend int { @static zero :: () -> int {...} }' or of an enum: int.zero()
    if (node == NULL && block_params == 0 && target) {
        Type *named = target;
        if (target->kind == TYPE_NAME) named = type_ident && type_ident->type && type_ident->type->kind == TYPE_ENUM ? type_ident->type : NULL;
        if (named && named->kind != TYPE_NAME && named->kind != TYPE_GENERIC_INSTANCE) {
            if (find_type_static(typer, named, func->identifier->name)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func->identifier, "%s already has a static function '%s'", type_to_str(named), func->identifier->name);
                func->identifier->flags |= IDENTIFIER_IS_POISONED;
                return false;
            }
            func->static_target = named;
            if (typer->parser->type_statics.capacity == 0) typer->parser->type_statics = da_init(8, sizeof(AstFunctionDefn *));
            da_append(&typer->parser->type_statics, func);
            return true;
        }
    }
    if (node == NULL || node->is_interface || node->type_params.count != block_params) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func->identifier, "A @static function of an extend block is for a struct, with the type parameters of the struct, and %s isn't one",
                         target_name ? type_to_str(target_name) : "the type");
        func->identifier->flags |= IDENTIFIER_IS_POISONED;
        return false;
    }
    AstIdentifier *existing = find_identifier_in_scope(node->static_members, func->identifier->name);
    if (existing == NULL) existing = get_struct_member(node, func->identifier->name);
    if (existing) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func->identifier, "%s already has a member '%s'", node->identifier->name, func->identifier->name);
        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)existing, "Here it is");
        func->identifier->flags |= IDENTIFIER_IS_POISONED;
        return false;
    }
    func->static_struct = node;   // Named after it, e.g Point.origin
    da_append(&node->static_members->identifiers, func->identifier);
    return true;
}

bool register_methods_early(Typer *typer, AstFile *file) {
    bool all_ok = true;
    for (int i = 0; i < file->statements.count; i++) {
        Ast *stmt = ((Ast **)file->statements.items)[i];

        if (stmt->kind == AST_STRUCT) {
            AstStruct *ast_struct = (AstStruct *)stmt;
            for (int j = 0; j < ast_struct->inside_methods.count; j++) {
                if (is_given_method_declaration(((AstDeclaration **)ast_struct->inside_methods.items)[j])) continue;
                if (!register_method_or_poison(typer, file, ((AstDeclaration **)ast_struct->inside_methods.items)[j])) all_ok = false;
            }
            continue;
        }

        if (stmt->kind != AST_DECLARATION || !(stmt->flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN)) continue;

        AstFunctionDefn *func = ((AstFunctionDefn **)((AstDeclaration *)stmt)->values.items)[0];
        if (func->head.head.kind == AST_FUNCTION_DEFN && func->static_of) {
            if (!register_extend_static(typer, file, func)) all_ok = false;
            continue;
        }
        if (!register_method_or_poison(typer, file, (AstDeclaration *)stmt)) all_ok = false;
    }
    if (!register_slice_interfaces(typer, file)) all_ok = false;
    return all_ok;
}

// The methods declared inside a struct are checked as if they were declared right after it
bool check_struct_statement(Typer *typer, AstStruct *ast_struct) {
    bool ok = check_struct_defn(typer, ast_struct);
    if (!ok) return false;

    // @implements(...) is checked at the declaration, as are the extend blocks of the struct with one
    if (ast_struct->type_params.count == 0 && !ast_struct->is_interface && ast_struct->identifier && ast_struct->identifier->type &&
        ast_struct->identifier->type->kind == TYPE_STRUCT) {
        int errors = diagnostics.count;
        implemented_interfaces(typer, (TypeStruct *)ast_struct->identifier->type, ast_struct->identifier->type);
        if (diagnostics.count != errors) return false;
    }

    AstBlock *scope = typer->current_scope;
    for (int i = 0; i < ast_struct->inside_methods.count; i++) {
        AstDeclaration *decl = ((AstDeclaration **)ast_struct->inside_methods.items)[i];
        if (is_given_method_declaration(decl)) continue;

        typer->current_scope = ast_struct->members->parent;
        ok = check_declaration(typer, decl);
        typer->current_scope = scope;
        if (!ok) return false;
    }
    return true;
}

// Returns the instance of a generic function for the given type arguments, making and checking it the first time
AstFunctionDefn *instantiate_generic_function(Typer *typer, AstFunctionDefn *generic, DynamicArray type_args, Ast *site) {
    Parser *parser = typer->parser;

    // A readable name of the instance e.g "max<int>". Instances with the same name are the same instance
    StringBuilder sb = sb_init(32);
    sb_append(&sb, "%s<", generic->identifier->name);
    for (int i = 0; i < type_args.count; i++) {
        sb_append(&sb, "%s", type_to_str(((Type **)type_args.items)[i]));
        if (i + 1 < type_args.count) sb_append(&sb, ", ");
    }
    sb_append(&sb, ">");
    char *name = sb_to_string(&sb);

    StringBuilder key_sb = sb_init(32);
    sb_append(&key_sb, "<");
    for (int i = 0; i < type_args.count; i++) {
        sb_append(&key_sb, "%s", type_identity(((Type **)type_args.items)[i]));
        if (i + 1 < type_args.count) sb_append(&key_sb, ", ");
    }
    sb_append(&key_sb, ">");
    char *key = sb_to_string(&key_sb);

    for (int i = 0; i < generic->instances.count; i++) {
        AstFunctionDefn *existing = ((AstFunctionDefn **)generic->instances.items)[i];
        if (strcmp(existing->instance_key, key) == 0) {
            return existing;
        }
    }

    if (typer->generic_depth >= GENERIC_DEPTH_LIMIT) {
        report_error_ast(parser, LABEL_ERROR, site, "Too many nested instantiations of generic functions (the limit is %d) while instantiating '%s'", GENERIC_DEPTH_LIMIT, name);
        report_error_ast(parser, LABEL_HINT, NULL, "A generic function that calls itself with a new type e.g f<T> calling f<[]T> never stops making new instances");
        typer->generic_depth_limit_reached = true;
        return NULL;
    }

    // Scope binding the type parameters to the type arguments, put between the instance and the scope the generic function is declared in
    AstBlock *scope    = ast_allocate(parser, sizeof(AstBlock));
    scope->head        = generic->body->head;
    scope->kind        = BLOCK_IMPERATIVE;
    scope->parent      = generic->body->parent;
    scope->statements  = da_init(1, sizeof(Ast *));
    scope->identifiers = da_init(type_args.count, sizeof(AstIdentifier *));
    scope->enclosing_function = generic->body->parent ? generic->body->parent->enclosing_function : NULL;

    for (int i = 0; i < generic->type_params.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)generic->type_params.items)[i];

        AstIdentifier *bound = ast_allocate(parser, sizeof(AstIdentifier));
        memcpy(bound, param, sizeof(AstIdentifier));
        bound->type   = ((Type **)type_args.items)[i];
        bound->scope  = scope;
        bound->flags |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_TYPE_ALIAS;
        da_append(&scope->identifiers, bound);
    }

    AstFunctionDefn *instance = reparse_generic_function(parser, generic, scope);
    if (!instance) return NULL;

    // An instance of a method on slices is a plain function, as slices have no struct to hold methods. So is an instance of a
    // generic method of a struct that isn't generic, as the struct has the generic method under that name already
    if (generic->method_struct) instance->is_method = false;

    AstIdentifier *ident = ast_allocate(parser, sizeof(AstIdentifier));
    memcpy(ident, generic->identifier, sizeof(AstIdentifier));
    ident->type = NULL; // Set when the instance is checked

    instance->identifier       = ident;
    instance->is_lambda        = generic->is_lambda;
    instance->generic_function = generic;
    instance->static_struct    = generic->static_struct; // e.g Box$int.convert$f64
    instance->type_args        = type_args;
    instance->instance_name    = name;
    instance->instance_key     = key;

    // Add the instance before it is checked, so that recursive calls with the same type arguments find it
    da_append(&generic->instances, instance);

    Typer saved_state = *typer;
    typer->current_file        = generic->head.head.file;
    typer->current_scope       = scope;
    typer->enclosing_loop      = NULL;
    typer->inside_declaration  = NULL;
    typer->array_literal_depth = 0;
    typer->generic_depth      += 1;

    Type *ok = check_function_defn(typer, instance);

    DynamicArray stack = typer->enclosing_function_stack; // Might have been reallocated while checking
    typer_restore_state(typer, saved_state);
    typer->enclosing_function_stack = stack;
    typer->inside_declaration       = saved_state.inside_declaration;
    typer->generic_depth            = saved_state.generic_depth;

    if (!ok) {
        // When the depth limit is reached, only the outermost instantiation gets a note
        if (!typer->generic_depth_limit_reached || typer->generic_depth == 0) {
            report_error_ast(parser, LABEL_NOTE, site, "... in %s, instantiated here", name);
        }
        return NULL;
    }

    ident->type = instance->head.type;
    return instance;
}

//
// The index of the generics that nothing instantiates. A generic is checked only for its instances, so the names in the
// body of one that isn't used, e.g a method of KeyedTable when the standard library is the program, would have no
// definition or hover. For 'saad index' each of them is checked once more with stand-in types: an empty struct for each
// type parameter, named like it. What the stand-ins can't do, e.g a member of T, is an error that isn't reported, and
// the statement is skipped
//

static Type *stand_in_type(Typer *typer, AstIdentifier *param) {
    TypeStruct *stand_in = generate_empty_struct_type(typer->parser, param->name);
    stand_in->node->head.flags   |= AST_FLAG_IS_TYPE_CHECKED;
    stand_in->head.size           = 8;
    stand_in->alignment           = 8;
    stand_in->qualified_name      = param->name; // Shown as T, e.g in the hover of a variable of type T
    return (Type *)stand_in;
}

static DynamicArray stand_in_types(Typer *typer, DynamicArray type_params) {
    DynamicArray types = da_init(type_params.count, sizeof(Type *));
    for (int i = 0; i < type_params.count; i++) {
        Type *type = stand_in_type(typer, ((AstIdentifier **)type_params.items)[i]);
        da_append(&types, type);
    }
    return types;
}

static void index_unused_generic_function(Typer *typer, AstFunctionDefn *generic) {
    if (!is_generic_function(generic) || generic->instances.count > 0 || generic->has_code_params) return;   // One with Code parameters needs the code of a call
    if (!(generic->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) || (generic->head.head.flags & AST_FLAG_HAS_ERRORS)) return;

    Typer saved_state = *typer;
    instantiate_generic_function(typer, generic, stand_in_types(typer, generic->type_params), (Ast *)generic);
    DynamicArray stack = typer->enclosing_function_stack;
    typer_restore_state(typer, saved_state);
    typer->enclosing_function_stack = stack;
}

static void index_unused_generic_struct(Typer *typer, AstStruct *generic) {
    if (generic->type_params.count == 0 || generic->instances.count > 0 || (generic->head.flags & AST_FLAG_HAS_ERRORS)) return;

    TypeGenericInstance *instance = ast_allocate(typer->parser, sizeof(TypeGenericInstance));
    instance->head.head.kind = AST_TYPE;
    instance->head.head.file = generic->head.file;
    instance->head.kind      = TYPE_GENERIC_INSTANCE;
    instance->head.name      = generic->identifier->name;
    instance->type_args      = stand_in_types(typer, generic->type_params);

    Typer saved_state = *typer;
    typer->current_file  = generic->head.file;
    typer->current_scope = generic->members->parent;
    instantiate_generic_struct(typer, instance);
    DynamicArray stack = typer->enclosing_function_stack;
    typer_restore_state(typer, saved_state);
    typer->enclosing_function_stack = stack;
}

static void index_unused_generics_of_declaration(Typer *typer, AstDeclaration *decl) {
    for (int i = 0; i < decl->values.count; i++) {
        AstExpr *value = ((AstExpr **)decl->values.items)[i];
        if (value->head.kind == AST_FUNCTION_DEFN) index_unused_generic_function(typer, (AstFunctionDefn *)value);
    }
}

static void index_unused_generics_of_file(Typer *typer, AstFile *file) {
    if (file->check_state != 2 && file->check_state != 1) return; // Not part of the program
    if (!program_index.with_std && is_std_file(file)) return;     // Not in the index

    for (int i = 0; i < file->statements.count; i++) {
        Ast *stmt = ((Ast **)file->statements.items)[i];
        if (stmt->flags & AST_FLAG_HAS_ERRORS) continue;
        if (stmt->kind == AST_DECLARATION) {
            index_unused_generics_of_declaration(typer, (AstDeclaration *)stmt);
        } else if (stmt->kind == AST_STRUCT) {
            AstStruct *ast_struct = (AstStruct *)stmt;
            for (int j = 0; j < ast_struct->inside_methods.count; j++) {
                index_unused_generics_of_declaration(typer, ((AstDeclaration **)ast_struct->inside_methods.items)[j]);
            }
            index_unused_generic_struct(typer, ast_struct);
        }
    }
}

void index_unused_generics(Typer *typer, DynamicArray files) {
    if (!program_index.enabled) return;
    diagnostics.muted += 1;
    typer->indexing_unused_generics = true;
    for (int i = 0; i < files.count; i++) {
        index_unused_generics_of_file(typer, ((AstFile **)files.items)[i]);
    }
    typer->indexing_unused_generics = false;
    diagnostics.muted -= 1;
}

// Infers the type arguments of a call to a generic function from the arguments and returns the instance to call
// Resolves a type as written in the signature of a generic function, where its names are declared
static Type *resolve_type_in_generic(Typer *typer, AstFunctionDefn *generic, Type *type) {
    AstBlock *scope       = typer->current_scope;
    AstFile  *file        = typer->current_file;
    AstFile  *parser_file = typer->parser->current_file;
    typer->current_scope = generic->body;
    if (generic->head.head.file) {
        typer->current_file         = generic->head.head.file;
        typer->parser->current_file = generic->head.head.file;
    }
    Type *resolved = resolve_type(typer, type);
    typer->current_scope        = scope;
    typer->current_file         = file;
    typer->parser->current_file = parser_file;
    return resolved;
}

// The type of a parameter of a generic function as written e.g []T, with the type parameters that are bound so far put in.
// NULL when it mentions one that isn't bound yet, or one in a way that isn't followed here
static Type *bound_param_type(Typer *typer, AstFunctionDefn *generic, TypeBinding *bindings, Type *type) {
    if (!type_mentions_any_type_param(type, generic->type_params)) return resolve_type_in_generic(typer, generic, type);

    switch (type->kind) {
    case TYPE_NAME: {
        int index = type_param_index(generic->type_params, type->name);
        if (index == -1 || bindings[index].kind == BINDING_NONE) return NULL;
        if (bindings[index].kind == BINDING_UNTYPED_INT)   return solidify_untyped_type(bindings[index].type);
        if (bindings[index].kind == BINDING_UNTYPED_FLOAT) return primitive_type(PRIMITIVE_FLOAT);
        return bindings[index].type;
    }
    case TYPE_POINTER: {
        Type *to = bound_param_type(typer, generic, bindings, ((TypePointer *)type)->pointer_to);
        return to ? (Type *)generate_pointer_to_type(typer->parser, to) : NULL;
    }
    case TYPE_ARRAY: {
        TypeArray *array = (TypeArray *)type;
        if (array->array_kind != ARRAY_SLICE) return NULL;
        Type *elem = bound_param_type(typer, generic, bindings, array->elem_type);
        return elem ? resolve_type(typer, (Type *)generate_slice_of(typer->parser, elem)) : NULL;
    }
    case TYPE_GENERIC_INSTANCE: {
        TypeGenericInstance *instance = (TypeGenericInstance *)type;
        TypeGenericInstance *copy = ast_allocate(typer->parser, sizeof(TypeGenericInstance));
        *copy = *instance;
        copy->type_args = da_init(instance->type_args.count, sizeof(Type *));
        for (int i = 0; i < instance->type_args.count; i++) {
            Type *arg = bound_param_type(typer, generic, bindings, ((Type **)instance->type_args.items)[i]);
            if (!arg) return NULL;
            da_append(&copy->type_args, arg);
        }
        return resolve_type_in_generic(typer, generic, (Type *)copy);
    }
    default:
        return NULL;
    }
}

// True for a short lambda that isn't checked yet e.g the x => x.name of users.map(x => x.name)
static bool is_unchecked_short_lambda(AstExpr *expr) {
    return expr->head.kind == AST_FUNCTION_DEFN && ((AstFunctionDefn *)expr)->is_short_lambda && !(expr->head.flags & AST_FLAG_IS_TYPE_CHECKED);
}

// An enum value without its enum, e.g .verbose, or flags of them, e.g .verbose | .color or ~.verbose, which need the enum
// that is wanted
static bool is_enum_values_expression(AstExpr *expr) {
    if (expr->head.kind == AST_ENUM_LITERAL) return true;
    if (expr->head.kind == AST_BINARY) {
        int op = ((AstBinary *)expr)->operator;
        if (op != '|' && op != '&' && op != '^') return false;
        return is_enum_values_expression(((AstBinary *)expr)->left) && is_enum_values_expression(((AstBinary *)expr)->right);
    }
    if (expr->head.kind == AST_UNARY && ((AstUnary *)expr)->operator == OP_BITWISE_NOT) return is_enum_values_expression(((AstUnary *)expr)->expr);
    return false;
}

// Gives a short lambda passed to a generic function its types: those of its parameters from the type parameters that the
// other arguments bound, and its result type, which may bind more of them e.g the U of map(f: (T) -> U)
static bool check_short_lambda_argument(Typer *typer, AstFunctionDefn *generic, TypeBinding *bindings, AstFunctionDefn *lambda, AstIdentifier *param) {
    Type *wanted = param->type;
    // A parameter of a type parameter, e.g f: F, is the function type that it is bound to, or the lambda gives it its type
    // when it needs none, e.g () => i * 10
    if (wanted->kind == TYPE_NAME) {
        int index = type_param_index(generic->type_params, wanted->name);
        if (index >= 0 && bindings[index].kind == BINDING_TYPED && bindings[index].type->kind == TYPE_FUNCTION) {
            wanted = bindings[index].type;
        } else if (index >= 0 && bindings[index].kind == BINDING_NONE && lambda->parameters.count == 0) {
            Type *lambda_type = check_short_lambda(typer, lambda, NULL, 0, NULL);
            if (!lambda_type) return false;
            bindings[index] = (TypeBinding){ lambda_type, BINDING_TYPED, (Ast *)lambda };
            return true;
        }
    }
    if (wanted->kind != TYPE_FUNCTION) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)lambda, "A lambda is given for the parameter '%s' of '%s', which is of type %s", param->name, generic->identifier->name, text_bold(type_to_str(param->type)));
        return false;
    }

    AstFunctionDefn *signature = ((TypeFunction *)wanted)->node;
    Type *param_types[32];
    int count = signature->parameters.count < 32 ? signature->parameters.count : 32;
    for (int i = 0; i < count; i++) {
        Type *written = ((AstIdentifier **)signature->parameters.items)[i]->type;
        param_types[i] = bound_param_type(typer, generic, bindings, written);
        if (param_types[i] == NULL) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)lambda, "Can't infer the type of the parameter %d of the lambda, which is %s for '%s'", i + 1, text_bold(type_to_str(written)), generic->identifier->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Give the type arguments at the call e.g %s<int>(...), or write the lambda with types e.g (x: int) -> int { return x; }", generic->identifier->name);
            return false;
        }
    }

    Type *return_type = NULL;
    if (signature->return_types.count == 1) {
        Type *written = ((Type **)signature->return_types.items)[0];
        return_type = bound_param_type(typer, generic, bindings, written); // NULL when it is to be inferred from the expression
    }

    Type *lambda_type = check_short_lambda(typer, lambda, param_types, count, return_type);
    if (!lambda_type) return false;
    return unify_types(typer, generic, bindings, wanted, lambda_type, (AstExpr *)lambda, param);
}

AstFunctionDefn *instantiate_generic_function_call(Typer *typer, AstFunctionCall *call, AstFunctionDefn *generic) {
    Parser *parser = typer->parser;

    Type *ok = check_function_defn(typer, generic);
    if (!ok) return NULL;

    int variadic_index = -1;
    for (int i = 0; i < generic->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)generic->parameters.items)[i];
        if (param->type && param->type->kind == TYPE_VARIADIC) {
            variadic_index = i;
            break;
        }
    }

    TypeBinding *bindings = calloc(generic->type_params.count, sizeof(TypeBinding));
    bool        *explicit = calloc(generic->type_params.count, sizeof(bool));
    Type *wanted_result = typer->call_result_type;   // e.g the type of a variable the result is assigned to
    typer->call_result_type = NULL;

    // The type arguments given at the call e.g max<f64>(a, b). For a method they are the method's own type parameters, the
    // ones that its receiver doesn't decide e.g the U of 'map :: method <T, U>(xs: []T, f: (T) -> U) -> [..]U'
    if (call->type_args.count > 0) {
        bool method_form = call->is_method_call;
        AstIdentifier *receiver = method_form && generic->parameters.count > 0 ? ((AstIdentifier **)generic->parameters.items)[0] : NULL;

        int own_count = 0;
        int *own = calloc(generic->type_params.count, sizeof(int));
        for (int i = 0; i < generic->type_params.count; i++) {
            AstIdentifier *type_param = ((AstIdentifier **)generic->type_params.items)[i];
            if (receiver && receiver->type && type_mentions_name(receiver->type, type_param->name)) continue;
            own[own_count++] = i;
        }

        if (call->type_args.count > own_count) {
            Type *extra = ((Type **)call->type_args.items)[own_count < call->type_args.count ? own_count : 0];
            if (own_count == 0) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)extra, "'%s' takes no type arguments%s", generic->identifier->name, receiver ? ", as its receiver decides its type parameters" : "");
            } else {
                report_error_ast(parser, LABEL_ERROR, (Ast *)extra, "'%s' takes %d type argument%s, but %d %s given", generic->identifier->name,
                    own_count, own_count == 1 ? "" : "s", call->type_args.count, call->type_args.count == 1 ? "was" : "were");
            }
            report_error_ast(parser, LABEL_NOTE, (Ast *)generic->identifier, "Here is the definition of '%s'", generic->identifier->name);
            return NULL;
        }

        for (int i = 0; i < call->type_args.count; i++) {
            Type **arg_ptr = &((Type **)call->type_args.items)[i];
            Type *type = resolve_type(typer, *arg_ptr);
            if (!type) return NULL;
            *arg_ptr = type;
            if (type->kind == TYPE_VOID) {
                AstIdentifier *type_param = ((AstIdentifier **)generic->type_params.items)[own[i]];
                report_error_ast(parser, LABEL_ERROR, (Ast *)type, "Type parameter '%s' of '%s' cannot be void", type_param->name, generic->identifier->name);
                return NULL;
            }

            bindings[own[i]].type   = type;
            bindings[own[i]].kind   = BINDING_TYPED;
            bindings[own[i]].source = (Ast *)type;
            explicit[own[i]] = true;
        }
        free(own);
    }

    DynamicArray lambdas       = da_init(1, sizeof(AstArgument *));
    DynamicArray lambda_params = da_init(1, sizeof(AstIdentifier *));
    for (int i = 0; i < call->arguments.count; i++) {
        AstArgument *arg = ((AstArgument **)call->arguments.items)[i];

        AstIdentifier *param = NULL;
        if (arg->ident) {
            for (int j = 0; j < generic->parameters.count; j++) {
                AstIdentifier *candidate = ((AstIdentifier **)generic->parameters.items)[j];
                if (strcmp(candidate->name, arg->ident->name) == 0) {
                    param = candidate;
                    break;
                }
            }
        } else if (variadic_index != -1 && i >= variadic_index) {
            param = ((AstIdentifier **)generic->parameters.items)[variadic_index];
        } else if (i < generic->parameters.count) {
            param = ((AstIdentifier **)generic->parameters.items)[i];
        }

        // Arguments that don't match a parameter are reported when checking the call against the instance
        if (param == NULL || param->type == NULL) continue;
        if (!type_mentions_any_type_param(param->type, generic->type_params)) continue;

        // A parameter whose type parameters were all given at the call is checked against the instance, like any other argument
        bool all_explicit = true;
        for (int j = 0; j < generic->type_params.count; j++) {
            AstIdentifier *type_param = ((AstIdentifier **)generic->type_params.items)[j];
            if (!explicit[j] && type_mentions_name(param->type, type_param->name)) {
                all_explicit = false;
                break;
            }
        }
        if (all_explicit) continue;

        // An argument that needs to know its type e.g the struct literal in points.add({1, 2}), is checked against the instance instead,
        // if its type parameters are already known e.g the T of add(value: T) from the receiver
        AstExpr *value = arg->value;
        bool needs_type = (value->head.kind == AST_STRUCT_LITERAL && ((AstStructLiteral *)value)->explicit_type == NULL) ||
                          value->head.kind == AST_ARRAY_LITERAL || is_enum_values_expression(value);
        bool all_bound = needs_type;
        for (int j = 0; j < generic->type_params.count; j++) {
            AstIdentifier *type_param = ((AstIdentifier **)generic->type_params.items)[j];
            if (!all_bound) break;
            if (type_mentions_name(param->type, type_param->name) && bindings[j].kind != BINDING_TYPED) {
                all_bound = false;
            }
        }
        if (all_bound) continue;

        // A short lambda gets its types from the other arguments, so it is checked after them
        if (is_unchecked_short_lambda(value)) {
            da_append(&lambdas, arg);
            da_append(&lambda_params, param);
            continue;
        }

        Type *arg_type = check_expression(typer, arg->value, NULL);
        if (!arg_type) return NULL;

        // A collection passed where a slice is wanted is passed as its elements e.g a [..]int for a []T
        Type *param_value_type = param->type->kind == TYPE_VARIADIC ? ((TypeVariadic *)param->type)->type : param->type;
        if (arg_type->kind == TYPE_STRUCT && param_value_type->kind == TYPE_ARRAY) {
            AstExpr *slice = collection_as_slice(typer, arg->value, NULL);
            if (slice) arg_type = slice->type;
        }

        // A spreaded slice or variadic gives the type of its elements to a variadic parameter
        if (arg->value->head.flags & AST_FLAG_EXPR_IS_SPREADED) {
            if (arg_type->kind == TYPE_ARRAY)    arg_type = ((TypeArray *)arg_type)->elem_type;
            if (arg_type->kind == TYPE_VARIADIC) arg_type = ((TypeVariadic *)arg_type)->type;
        }

        bool unified = unify_types(typer, generic, bindings, param->type, arg_type, arg->value, param);
        if (!unified) return NULL;
    }

    // A result of a type parameter that nothing bound takes the type that is wanted of the call, which can give a lambda its
    // types, e.g the F of escape :: <F>(f: F) -> F in 'return escape(x => x + n);'
    if (wanted_result && !is_untyped_type(wanted_result) && generic->return_types.count == 1) {
        Type *result = ((Type **)generic->return_types.items)[0];
        int index = result->kind == TYPE_NAME ? type_param_index(generic->type_params, result->name) : -1;
        if (index >= 0 && bindings[index].kind == BINDING_NONE) bindings[index] = (TypeBinding){ wanted_result, BINDING_TYPED, (Ast *)call };
    }

    for (int i = 0; i < lambdas.count; i++) {
        AstArgument   *arg   = ((AstArgument **)lambdas.items)[i];
        AstIdentifier *param = ((AstIdentifier **)lambda_params.items)[i];
        if (!check_short_lambda_argument(typer, generic, bindings, (AstFunctionDefn *)arg->value, param)) return NULL;
    }

    DynamicArray type_args = da_init(generic->type_params.count, sizeof(Type *));
    for (int i = 0; i < generic->type_params.count; i++) {
        AstIdentifier *type_param = ((AstIdentifier **)generic->type_params.items)[i];
        TypeBinding binding = bindings[i];

        if (binding.kind == BINDING_NONE) {
            report_error_token(parser, LABEL_ERROR, call->paren_start_token, "Cannot infer the type parameter '%s' of '%s', as no argument gives it a type", type_param->name, generic->identifier->name);
            report_error_ast(parser, LABEL_NOTE, (Ast *)generic->identifier, "Here is the definition of '%s'", generic->identifier->name);
            report_error_ast(parser, LABEL_HINT, NULL, "Give the type at the call e.g %s<int>(...)", generic->identifier->name);
            return NULL;
        }

        // Untyped literals get the same type they get everywhere else e.g x := 1
        Type *type = binding.type;
        if (binding.kind == BINDING_UNTYPED_INT)   type = solidify_untyped_type(type);
        if (binding.kind == BINDING_UNTYPED_FLOAT) type = primitive_type(PRIMITIVE_FLOAT);

        if (type->kind == TYPE_VOID) {
            report_error_ast(parser, LABEL_ERROR, binding.source, "Type parameter '%s' of '%s' cannot be void", type_param->name, generic->identifier->name);
            return NULL;
        }
        if (type_param->constraint && !check_constraint(typer, generic, type_param, type, binding.source)) return NULL;

        da_append(&type_args, type);
    }
    free(bindings);
    free(explicit);

    return instantiate_generic_function(typer, generic, type_args, (Ast *)call);
}

// A type parameter with a constraint, e.g the S of 'totalArea :: <S: Shape>(shapes: []S)': its type must have the methods
// of the interface, which are called on a pointer to it. The interface is found where the generic function is
bool check_constraint(Typer *typer, AstFunctionDefn *generic, AstIdentifier *type_param, Type *type, Ast *site) {
    Parser *parser = typer->parser;
    AstBlock *scope = typer->current_scope;
    typer->current_scope = generic->body->parent ? generic->body->parent : scope;
    Type *constraint = resolve_type(typer, type_param->constraint);
    typer->current_scope = scope;
    if (!constraint) return false;
    if (!is_interface_type(constraint)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)type_param->constraint, "The constraint of '%s' is a %s, but a constraint is an interface", type_param->name, type_to_str(constraint));
        return false;
    }
    type_param->constraint = constraint;

    char why[512];
    Type *pointer = (Type *) generate_pointer_to_type(parser, type);
    if (interface_mismatch(typer, (TypeStruct *)constraint, pointer, why, sizeof(why))) {
        report_error_ast(parser, LABEL_ERROR, site, "'%s' of '%s' must be a %s, but it is %s", type_param->name, generic->identifier->name, type_to_str(constraint), type_to_str(type));
        report_error_ast(parser, LABEL_HINT, NULL, "%s", why);
        return false;
    }
    return true;
}

// The default value of a struct member e.g the 30 in 'age: int = 30;', or NULL
AstExpr *member_default_value(AstIdentifier *member) {
    AstDeclaration *decl = member->decl;
    if (decl == NULL || decl->values.count == 0) return NULL;

    for (int i = 0; i < decl->idents.count && i < decl->values.count; i++) {
        if (((AstIdentifier **)decl->idents.items)[i] == member) return ((AstExpr **)decl->values.items)[i];
    }
    return NULL;
}

// Checks an anonymous struct or enum e.g struct { name: string; age: int; } and gives it its name. Anonymous types with the same
// name have the same members, so the first one with a name is the type for all of them
Type *resolve_anonymous_type(Typer *typer, Type *type) {
    Parser *parser = typer->parser;
    StringBuilder sb  = sb_init(64);
    StringBuilder key = sb_init(64); // With the namespaces of the member types
    sb_append(&key, "struct { ");

    if (type->kind == TYPE_STRUCT) {
        TypeStruct *struct_type = (TypeStruct *)type;
        AstStruct  *node        = struct_type->node;
        if (node->head.flags & AST_FLAG_IS_TYPE_CHECKED) return type;

        Typer saved_state = *typer;
        bool ok = check_struct_defn(typer, node);
        DynamicArray stack = typer->enclosing_function_stack;
        typer_restore_state(typer, saved_state);
        typer->enclosing_function_stack = stack;
        typer->inside_declaration       = saved_state.inside_declaration;
        if (!ok) return NULL;

        sb_append(&sb, "struct { ");
        DynamicArray members = node->members->identifiers;
        for (int i = 0; i < members.count; i++) {
            AstIdentifier *member = ((AstIdentifier **)members.items)[i];
            sb_append(&sb, "%s: %s", member->name, type_to_str(member->type));
            sb_append(&key, "%s: %s", member->name, type_identity(member->type));

            // The default value is a part of the type, so structs with different defaults are different types
            AstExpr *value = member_default_value(member);
            if (value && value->head.file) {
                int start = value->head.start.input_idx;
                int end   = value->head.end.input_idx;
                sb_append(&sb, " = %.*s", end - start, value->head.file->text + start);
                sb_append(&key, " = %.*s", end - start, value->head.file->text + start);
            }
            sb_append(&sb, "; ");
            sb_append(&key, "; ");
        }
        sb_append(&sb, "}");
    } else {
        TypeEnum *enum_type = (TypeEnum *)type;
        AstEnum  *node      = enum_type->node;
        if (node->head.flags & AST_FLAG_IS_TYPE_CHECKED) return type;

        Type *ok = check_enum_defn(typer, node);
        if (!ok) return NULL;

        bool has_values = false;
        for (int i = 0; i < node->enumerators.count; i++) {
            if (((AstEnumerator **)node->enumerators.items)[i]->expr) has_values = true;
        }

        sb_append(&sb, "enum { ");
        for (int i = 0; i < node->enumerators.count; i++) {
            AstEnumerator *etor = ((AstEnumerator **)node->enumerators.items)[i];
            if (has_values) sb_append(&sb, "%s = %d", etor->name, etor->value);
            else            sb_append(&sb, "%s", etor->name);
            if (i + 1 < node->enumerators.count) sb_append(&sb, ", ");
        }
        sb_append(&sb, " }");
    }

    char *name = sb_to_string(&sb);
    char *identity = type->kind == TYPE_STRUCT ? (sb_append(&key, "}"), sb_to_string(&key)) : name;
    for (int i = 0; i < typer->anonymous_types.count; i++) {
        Type *existing = ((Type **)typer->anonymous_types.items)[i];
        if (existing->kind == type->kind && strcmp(type_identity(existing), identity) == 0) {
            return existing;
        }
    }

    type->name = name;
    if (type->kind == TYPE_STRUCT) {
        ((TypeStruct *)type)->identifier->name = name;
        ((TypeStruct *)type)->qualified_name   = identity;
    } else {
        ((TypeEnum *)type)->identifier->name = name;
    }
    da_append(&typer->anonymous_types, type);
    (void)parser;
    return type;
}

static Type *resolve_type_from_value(Typer *typer, TypeFromValue *type);
static bool is_descriptor_pointer(Typer *typer, Type *type);
static AstExpr *make_type_value(Typer *typer, Type *type, Ast *site);

// Code of a parameter that takes code is ast.Code now, e.g (c: ast.Code) or (c: ast.Expr<bool>), in a file that imports ast
static void hint_code_of_ast(Typer *typer, const char *name) {
    if (strcmp(name, "Code") != 0) return;
    report_error_ast(typer->parser, LABEL_HINT, NULL, "Code is ast.Code: write 'import ast;' and take (c: ast.Code), or (c: ast.Expr<bool>) for an expression of a type");
}

// The node of ast of a parameter of ast.FunctionCall or ast.Expr<T>, which must be an expression. True for Code
static bool resolve_code_node(Typer *typer, TypeCode *code) {
    if (!code->node_name || code->node || code->is_resolved) return true;
    Type *type = (Type *)code;
    if (typer->parser->ast_file == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)type, "Compiler Error: std/prelude/ast.sd isn't in the prelude");
        return false;
    }
    Ast name = type->head;   // ast.FunctionCall, for the index
    name.end = code->name_end;
    Type *node = ast_type(typer, code->node_name, &name);
    if (!node) return false;
    code->is_resolved = true;
    if (strcmp(code->node_name, "Code") == 0) return true;   // ast.Code: any expression
    Ast nowhere = { .kind = AST_TYPE, .file = type->head.file };
    Type *code_type = ast_type(typer, "Code", &nowhere), *expr_type = ast_type(typer, "Expr", &nowhere);
    if (!code_type || !expr_type) return false;
    bool is_node = node->kind == TYPE_STRUCT && embeds_first((TypeStruct *)node, (TypeStruct *)code_type);
    if (!is_node || !embeds_first((TypeStruct *)node, (TypeStruct *)expr_type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)type, "A parameter of ast takes the code of an expression, e.g ast.Expr<bool> or ast.FunctionCall, but ast.%s isn't one", code->node_name);
        if (is_node) report_error_ast(typer->parser, LABEL_HINT, NULL, "Statements and other code can't be given yet");
        else         report_error_ast(typer->parser, LABEL_HINT, NULL, "Take a pointer to it, e.g *ast.%s", code->node_name);
        return false;
    }
    code->node = (TypeStruct *)node;
    return true;
}

Type *resolve_type(Typer *typer, Type *type) {
    if (is_primitive_type(type->kind)) {
        return type;
    }

    if (type->kind == TYPE_FROM_VALUE) return resolve_type_from_value(typer, (TypeFromValue *)type);
    if (type->kind == TYPE_CODE) {   // ast.Expr<T>: T is resolved
        TypeCode *code = (TypeCode *)type;
        if (!resolve_code_node(typer, code)) return NULL;
        if (code->of) {
            Type *of = resolve_type(typer, code->of);
            if (!of) return NULL;
            code->of = of;
        }
        return type;
    }

    if (type->kind == TYPE_ENUM) {
        if (((TypeEnum *)type)->node && ((TypeEnum *)type)->node->is_anonymous) {
            return resolve_anonymous_type(typer, type);
        }
        return type;
    }

    if (type->kind == TYPE_STRUCT && ((TypeStruct *)type)->node && ((TypeStruct *)type)->node->is_anonymous) {
        return resolve_anonymous_type(typer, type);
    }

    if (type->kind == TYPE_STRING) {
        TypeString *type_string = (TypeString *)type;

        if (typer->type_string == NULL) {
            AstIdentifier *type_string_identifier = lookup_from_scope(typer->parser, typer->current_scope, "String");

            if (!type_string_identifier) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)type_string, "Compiler Error: Failed to find the 'String' struct");
                return NULL;
            }

            if (type_string_identifier->type == NULL || type_string_identifier->type->kind != TYPE_STRUCT) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)type_string, "Compiler Error: Type 'String' was unresolved or of a different type in typechecking");
                return NULL;
            }
            
            // Construct a global instance of TypeString with the struct definition of the struct "String" found in the strings.sd package
            TypeString *str = ast_allocate(typer->parser, sizeof(TypeString));
            str->head.head.kind  = AST_TYPE;
            str->head.head.file  = type_string_identifier->head.file;
            str->head.head.start = type_string_identifier->type->head.start;
            str->head.head.end   = type_string_identifier->type->head.end;
            str->head.head.flags = AST_FLAG_COMPILER_GENERATED;
            str->head.kind       = TYPE_STRING;
            str->head.size       = 16;
            str->struct_defn     = (TypeStruct *)type_string_identifier->type;

            typer->type_string = str;
        }

        type_string->struct_defn      = typer->type_string->struct_defn;
        type_defn_string->struct_defn = typer->type_string->struct_defn;

        return (Type *) type_string;
    }

    if (type->kind == TYPE_ANY) {
        if (!typer->inside_extern_block)  {
            TypeAny *any = (TypeAny *)type;
    
            // Look for the Any :: struct {...} in the "runtime" package
            // dump_scope_recursive(typer->parser, typer->current_scope);

            if (typer->type_any == NULL) {
                AstIdentifier *type_any_identifier = lookup_from_scope(typer->parser, typer->current_scope, "Any");

                if (!type_any_identifier) {
                    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)any, "Compiler Error: Failed to find the 'Any' struct in reflect.sd");
                    return NULL;
                }

                if (type_any_identifier->type == NULL || type_any_identifier->type->kind != TYPE_STRUCT) {
                    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)any, "Compiler Error: Type 'Any' was unresolved or of a different type in typechecking");
                    return NULL;
                }

                // if (strcmp(type_any_identifier->head.file->absolute_path, "reflect") != 0) {
                //     report_error_ast(typer->parser, LABEL_ERROR, (Ast *)any, "Compiler Error: Type 'Any' was linked to a different 'Any' than that found in reflect.sd");
                //     return NULL;
                // }
                
                // Construct a global instance of TypeAny with the struct definition of the struct "Any" found in the reflect.sd package
                TypeAny *any = ast_allocate(typer->parser, sizeof(TypeAny));
                any->head.head.kind  = AST_TYPE;
                any->head.head.file  = type_any_identifier->head.file;
                any->head.head.start = type_any_identifier->type->head.start;
                any->head.head.end   = type_any_identifier->type->head.end;
                any->head.head.flags = AST_FLAG_COMPILER_GENERATED;
                any->head.kind       = TYPE_ANY;
                any->head.size       = 16;
                any->struct_defn     = (TypeStruct *)type_any_identifier->type;

                typer->type_any = any;
            }

            any->struct_defn = typer->type_any->struct_defn;
        }

        return type;
    }

    if (type->kind == TYPE_NAME) {
        AstIdentifier *ident = lookup_type_identifier(typer, type->name, (Ast *)type);
        if (ident == NULL && strchr(type->name, '.')) return NULL; // Reported by lookup_type_identifier
        if (ident == NULL) {
            if (!is_poisoned_name(typer->parser, type->name)) report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(type), "Unknown type '%s'", type_to_str(type));
            hint_code_of_ast(typer, type->name);
            return NULL;
        }
        if (is_poisoned(ident)) return NULL;
        report_if_deprecated(typer, ident, (Ast *)type);

        if (ident->flags & IDENTIFIER_IS_AMBIGUOUS) {
            AstIdentifier *first = ((AstIdentifier **)ident->ambiguous.items)[0];
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(type), "'%s' is ambiguous. It is declared in more than one of the namespaces you use", type->name);
            for (int i = 0; i < ident->ambiguous.count; i++) {
                AstIdentifier *candidate = ((AstIdentifier **)ident->ambiguous.items)[i];
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)candidate, "In '%s'", namespace_of(candidate));
            }
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Write it with its namespace e.g %s.%s", namespace_of(first), type->name);
            return NULL;
        }

        // A constant that has not been checked yet might be a type alias declared further down e.g 'b: Byte' before 'Byte :: u8;'
        if (ident->decl && (ident->decl->flags & DECLARATION_CONSTANT) && !(ident->flags & IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN)) {
            bool ok = check_declaration_of(typer, ident);
            if (!ok) return NULL;
        }

        index_type_name_use((Ast *)type, ident);

        // A constant made by eval that gives a *Type is that type, e.g Buffer :: eval pickType(); then b: Buffer
        if (ident->decl && (ident->decl->flags & DECLARATION_CONSTANT) && ident->decl->values.count == 1 && is_descriptor_pointer(typer, ident->type)) {
            AstExpr *value = ((AstExpr **)ident->decl->values.items)[0];
            if (value->head.kind == AST_RUN) {
                TypeFromValue from = {0};
                from.head.head = type->head;
                from.head.kind = TYPE_FROM_VALUE;
                from.run       = (AstRun *)value;
                return resolve_type_from_value(typer, &from);
            }
        }

        if (ident->type == NULL || !identifier_is_type(ident)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(type), "'%s' is not a type", type->name);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(ident), "Here is the declaration of '%s'", ident->name);
            return NULL;
        }

        if (ident->type && ident->type->kind == TYPE_STRUCT && ((TypeStruct *)ident->type)->node->type_params.count > 0) {
            AstStruct *generic = ((TypeStruct *)ident->type)->node;
            AstIdentifier *param = ((AstIdentifier **)generic->type_params.items)[0];
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(type), "Generic struct '%s' is missing its type arguments", type->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Give it a type for '%s', e.g %s<int>", param->name, type->name);
            return NULL;
        }

        // A struct declared further down is checked now, so that its members are known e.g 'holder: Outer' before 'Outer :: struct {...}'.
        // While sizing structs, the sizing itself takes care of the order
        if (ident->type && ident->type->kind == TYPE_STRUCT && typer->struct_check_depth == 0) {
            AstStruct *node = ((TypeStruct *)ident->type)->node;
            if (node && !(node->head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
                Typer saved_state = *typer;
                bool ok = check_struct_defn(typer, node);
                typer_restore_state(typer, saved_state);
                typer->inside_declaration = saved_state.inside_declaration;
                if (!ok) return NULL;
            }
        }

        // An enum declared further down has no size before it is checked, so it is checked now. Otherwise a type made of
        // it gets its size from the unchecked enum, e.g '[3]Kind' before 'Kind :: enum {...}' would have size 0
        if (ident->type && ident->type->kind == TYPE_ENUM) {
            AstEnum *node = ((TypeEnum *)ident->type)->node;
            if (node && !(node->head.flags & AST_FLAG_IS_TYPE_CHECKED) && !node->is_being_checked) {
                Typer saved_state = *typer;
                Type *ok = check_enum_defn(typer, node);
                typer_restore_state(typer, saved_state);
                typer->inside_declaration = saved_state.inside_declaration;
                if (!ok) return NULL;
            }
        }

        return ident->type;
    }

    if (type->kind == TYPE_GENERIC_INSTANCE) {
        TypeStruct *instance = instantiate_generic_struct(typer, (TypeGenericInstance *)(type));
        if (!instance) return NULL;

        return (Type *)(instance);
    }

    if (type->kind == TYPE_POINTER) {
        TypePointer *ptr = (TypePointer *)(type);

        Type *points_to = resolve_type(typer, ptr->pointer_to);
        if (!points_to) return NULL;

        ptr->pointer_to = points_to;
        return (Type *)(ptr);
    }

    if (type->kind == TYPE_VARIADIC) {
        TypeVariadic *variadic = (TypeVariadic *)type;

        Type *resolved_type = resolve_type(typer, variadic->type);
        if (!resolved_type) return NULL;

        variadic->type = resolved_type;
        
        return (Type *)variadic;
    }

    if (type->kind == TYPE_ARRAY) {
        TypeArray *array = (TypeArray *)(type);

        // Resolve the size of any inner element type
        Type *elem_type = resolve_type(typer, array->elem_type);
        if (!elem_type) return NULL;

        if (elem_type->kind == TYPE_VOID) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(elem_type), "Invalid type. Cannot have %s of type void", text_bold("array"));
            report_error_ast(typer->parser, LABEL_HINT, (Ast *)(elem_type), "If you wanted the array to accept any type, then make it []any");
            return NULL;
        }

        array->elem_type = elem_type;

        // Resolve the type of the .data member
        AstIdentifier *memberData = get_struct_member(array->struct_defn->node, "data");
        if (memberData == NULL) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)array, "Compiler Error: Failed to resolve .data member on array");
            return NULL;
        }
        ((TypePointer *)memberData->type)->pointer_to = elem_type;

        switch (array->array_kind) {
        case ARRAY_FIXED: {
            assert(array->capacity_expr);

            Type *cap_type = check_expression(typer, array->capacity_expr, NULL);
            if (!cap_type) return NULL;
            fold_type_descriptor_reads(typer, &array->capacity_expr);   // e.g [Color.type.values.count]int

            AstExpr *const_expr = simplify_expression(typer->const_evaluator, typer->current_scope, array->capacity_expr);
            if (const_expr->head.kind != AST_LITERAL || ((AstLiteral *)(const_expr))->kind != LITERAL_INTEGER) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(array->capacity_expr), "Size of the array must be an integer constant");
                return NULL;
            }

            long long capacity = ((AstLiteral *)(const_expr))->as.value.integer;
            if (capacity < 0) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(array->capacity_expr), "Size of the array must be non-negative. Value is %lld", capacity);
                return NULL;
            }

            array->capacity  = capacity;
            array->count     = capacity;
            array->head.size = capacity * elem_type->size;
            break;
        }
        case ARRAY_SLICE: {
            array->capacity  = 0;
            array->count     = 0;
            array->head.size = 16; // Reserve 16 bytes for .data, .count
            break;
        }
        case ARRAY_DYNAMIC: {
            array->capacity  = 2;
            array->count     = 0;
            array->head.size = 32; // Reserve 32 bytes for .data, .count, .capacity and .elemSize
            break;
        }
        }

        return (Type *)(array);
    }

    if (type->kind == TYPE_FUNCTION) {
        TypeFunction *func_type = (TypeFunction *) type;

        for (int i = 0; i < func_type->node->parameters.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)func_type->node->parameters.items)[i];
            Type *resolved_type = resolve_type(typer, param->type);
            if (!resolved_type) return NULL;
            param->type = resolved_type;
        }

        for (int i = 0; i < func_type->node->return_types.count; i++) {
            Type **return_type_ptr = &((Type **)func_type->node->return_types.items)[i];
            Type *resolved_type = resolve_type(typer, *return_type_ptr);
            if (!resolved_type) return NULL;
            *return_type_ptr = resolved_type;
        }

        return (Type *)func_type;
    }

    if (type->kind == TYPE_STRUCT) {
        if (type->flags & TYPE_IS_FULLY_SIZED) {
            return type;
        }
        // A struct whose members have an error. That is reported, so its uses fail without another error
        TypeStruct *struct_type = (TypeStruct *)type;
        if (struct_type->node && (struct_type->node->head.flags & AST_FLAG_HAS_ERRORS) && errors_reported()) return NULL;

        // A struct declared further down that got here by its type instead of its name, e.g the parameter of a short lambda
        // given to a generic, 'cars.countWhere(car => car.isActive)' before 'Car :: struct {...}'. It is checked now, like
        // a struct named further down is
        AstStruct *node = struct_type->node;
        if (node && !(node->head.flags & AST_FLAG_IS_TYPE_CHECKED) && typer->struct_check_depth == 0) {
            Typer saved_state = *typer;
            bool ok = check_struct_defn(typer, node);
            typer_restore_state(typer, saved_state);
            typer->inside_declaration = saved_state.inside_declaration;
            if (!ok) return NULL;
            if (type->flags & TYPE_IS_FULLY_SIZED) return type;
        }
        XXX;
    }

    report_error_ast(typer->parser, LABEL_ERROR, (Ast *) type, "Compiler Error: Failed to resolve type %s", type_to_str(type));

    return NULL;
}

unsigned long long max_integer_value(TypePrimitive *type) {
    switch (type->kind) {
    case PRIMITIVE_UINT: return U32_MAX;
    case PRIMITIVE_INT:  return S32_MAX;
    case PRIMITIVE_CHAR: return U8_MAX;
    case PRIMITIVE_U8:  return U8_MAX;
    case PRIMITIVE_U16: return U16_MAX;
    case PRIMITIVE_U32: return U32_MAX;
    case PRIMITIVE_U64: return U64_MAX;
    case PRIMITIVE_I8:  return S8_MAX;
    case PRIMITIVE_I16: return S16_MAX;
    case PRIMITIVE_I32: return S32_MAX;
    case PRIMITIVE_I64: return S64_MAX;
    case PRIMITIVE_UNTYPED_INT: return U64_MAX;
    default:
        fprintf(stderr, "Internal compiler error: Unknown type kind %d in max_integer_value()", type->kind);
        return U64_MAX;
    }
}

bool leads_to_integer_overflow(Typer *typer, Type *lhs_type, AstExpr *expr) {
    assert(lhs_type);
    if (expr == NULL) return true;
    if (lhs_type->kind != TYPE_INTEGER && lhs_type->kind != TYPE_ENUM) return true;

    if (lhs_type->kind == TYPE_ENUM) {
        // @TODO - Handle assignment to enum with integer that might be too large
        return true;
    }

    // A constant, e.g 'Big :: 300;', is checked by its value
    AstExpr *site = expr;
    for (int depth = 0; depth < 16 && is_literal_identifier(expr); depth++) {
        AstIdentifier *ident = ((AstLiteral *)expr)->as.value.identifier.resolved_identifier;
        if (ident && ident->imported_from) ident = ident->imported_from;
        if (!ident || !(ident->flags & IDENTIFIER_IS_CONSTANT) || !ident->value) return true;
        AstExpr *value = ident->value;
        if (value->head.kind == AST_LITERAL && ((AstLiteral *)value)->kind == LITERAL_INTEGER) {
            long long n = ((AstLiteral *)value)->as.value.integer;
            TypePrimitive *prim = (TypePrimitive *)lhs_type;
            unsigned long long max_value = max_integer_value(prim);
            bool is_signed = prim->kind == PRIMITIVE_I8 || prim->kind == PRIMITIVE_I16 || prim->kind == PRIMITIVE_I32 || prim->kind == PRIMITIVE_I64 || prim->kind == PRIMITIVE_INT || prim->kind == PRIMITIVE_UNTYPED_INT;
            bool big       = ((AstLiteral *)value)->as.flags & VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER; // e.g 0xFFFF_FFFF_FFFF_FFFF
            bool too_big   = (n >= 0 || big) && (unsigned long long) n > max_value;
            bool too_small = n < 0 && !big && (!is_signed || (unsigned long long)(-(n + 1)) > max_value);
            if (too_big || too_small) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)site, "Assignment produces an integer overflow. '%s' is %lld, which doesn't fit in %s", ident->name, n, text_bold(type_to_str(lhs_type)));
                return false;
            }
            return true;
        }
        expr = value;
    }
    if (expr != site) return true;  // A constant of an expression

    if (expr->head.kind == AST_LITERAL) {
        AstLiteral *lit = (AstLiteral *)(expr);

        if (lit->kind == LITERAL_INTEGER) {
            assert(is_primitive_type(lhs_type->kind));
            // assert(lit->as.value.integer >= 0);

            TypePrimitive *prim_type = (TypePrimitive *)(lhs_type);
            unsigned long long lit_value = (unsigned long long) lit->as.value.integer;
            unsigned long long max_value = max_integer_value(prim_type);

            // A negative value, e.g a constant -5 that was folded into a literal, fits a signed type down to its minimum
            long long n = lit->as.value.integer;
            bool is_signed = prim_type->kind == PRIMITIVE_I8 || prim_type->kind == PRIMITIVE_I16 || prim_type->kind == PRIMITIVE_I32 || prim_type->kind == PRIMITIVE_I64 || prim_type->kind == PRIMITIVE_INT || prim_type->kind == PRIMITIVE_UNTYPED_INT;
            bool big = lit->as.flags & VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER;
            if (n < 0 && is_signed && !big) lit_value = (unsigned long long)(-(n + 1));

            if (lit_value > max_value) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(lit), "Assignment produces an integer overflow. Max value of type %s is %llu", text_bold(type_to_str(lhs_type)), max_value);
                return false;
            }
        } 
    }
    // Expr is complex so we just let it slide. 
    // @Note - When we can evaluate expressions, we should
    // be able to handle checking overflow situations.
    return true;
}

// Returns the concrete type of an untyped type. E.g untyped(int) -> int
Type *solidify_untyped_type(Type *untyped_type) {
    assert(is_untyped_type(untyped_type));

    TypePrimitive *prim = (TypePrimitive *) untyped_type;

    if (prim->kind == PRIMITIVE_UNTYPED_INT) {
        // @Incomplete - We should give it the lowest representable integer type based on the integer value
        return primitive_type(PRIMITIVE_INT);
    }

    return untyped_type;
}

// The value of an untyped integer constant expression, e.g 68719476736 / 4096 or Big / 4096 with 'Big :: 68719476736;'.
// 'big' is set for a value above the biggest i64, e.g 0xFFFF_FFFF_FFFF_FFFF. Returns false if it isn't known
static bool untyped_integer_value(AstExpr *expr, long long *out, bool *big, int depth) {
    if (expr == NULL || depth > 32) return false;
    switch (expr->head.kind) {
    case AST_LITERAL: {
        AstLiteral *lit = (AstLiteral *)expr;
        if (lit->kind == LITERAL_INTEGER) {
            *out = lit->as.value.integer;
            if (lit->as.flags & VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER) *big = true;
            return true;
        }
        if (lit->kind == LITERAL_IDENTIFIER) {
            AstIdentifier *ident = lit->as.value.identifier.resolved_identifier;
            if (ident && ident->imported_from) ident = ident->imported_from;
            if (!ident || !(ident->flags & IDENTIFIER_IS_CONSTANT) || !ident->value) return false;
            return untyped_integer_value(ident->value, out, big, depth + 1);
        }
        return false;
    }
    case AST_UNARY: {
        AstUnary *unary = (AstUnary *)expr;
        long long v;
        if (!untyped_integer_value(unary->expr, &v, big, depth + 1)) return false;
        if (unary->operator == OP_UNARY_MINUS)  { *out = (long long)(0ULL - (unsigned long long)v); return true; }
        if (unary->operator == OP_BITWISE_NOT)  { *out = ~v; return true; }
        return false;
    }
    case AST_BINARY: {
        AstBinary *bin = (AstBinary *)expr;
        long long a, b;
        if (!untyped_integer_value(bin->left, &a, big, depth + 1))  return false;
        if (!untyped_integer_value(bin->right, &b, big, depth + 1)) return false;
        unsigned long long ua = (unsigned long long)a, ub = (unsigned long long)b;
        switch ((int)bin->operator) {
        case '+': *out = (long long)(ua + ub); return true;
        case '-': *out = (long long)(ua - ub); return true;
        case '*': *out = (long long)(ua * ub); return true;
        case '/': if (b == 0 || (a == LLONG_MIN && b == -1)) return false; *out = a / b; return true;
        case '%': if (b == 0 || (a == LLONG_MIN && b == -1)) return false; *out = a % b; return true;
        case '|': *out = a | b; return true;
        case '&': *out = a & b; return true;
        case '^': *out = a ^ b; return true;
        case TOKEN_BITWISE_SHIFT_LEFT:  if (b < 0 || b >= 64) return false; *out = (long long)(ua << b); return true;
        case TOKEN_BITWISE_SHIFT_RIGHT: if (b < 0 || b >= 64) return false; *out = a >> b; return true;
        default: return false;
        }
    }
    default:
        return false;
    }
}

// The concrete type of an untyped expression, from its value: an untyped integer is an int,
// or an i64 when it doesn't fit an int (u64 above the biggest i64), e.g 'x := 68719476736;' is an i64
Type *solidify_untyped_expr(AstExpr *expr, Type *untyped_type) {
    if (untyped_type->kind != TYPE_INTEGER || ((TypePrimitive *)untyped_type)->kind != PRIMITIVE_UNTYPED_INT) return solidify_untyped_type(untyped_type);

    long long value = 0;
    bool big = false;
    if (untyped_integer_value(expr, &value, &big, 0)) {
        if (big)                                     return primitive_type(PRIMITIVE_U64);
        if (value > S32_MAX || value < -S32_MAX - 1) return primitive_type(PRIMITIVE_I64);
    }
    return primitive_type(PRIMITIVE_INT);
}

// An untyped integer constant expression folded into a literal of the type its value fits in, e.g (Big / 4096) is the
// literal 16777216, an int, so it isn't computed in a type that Big doesn't fit. Returns the expression if it isn't constant
AstExpr *fold_untyped_integer(Typer *typer, AstExpr *expr) {
    if (!expr->type || expr->type->kind != TYPE_INTEGER || ((TypePrimitive *)expr->type)->kind != PRIMITIVE_UNTYPED_INT) return expr;
    if (expr->head.kind == AST_LITERAL && ((AstLiteral *)expr)->kind == LITERAL_INTEGER) return expr;

    long long value = 0;
    bool big = false;
    if (!untyped_integer_value(expr, &value, &big, 0)) return expr;

    AstLiteral *lit = (AstLiteral *)make_literal_integer(typer->const_evaluator, value);
    lit->head.head.start = expr->head.start;
    lit->head.head.end   = expr->head.end;
    lit->head.head.file  = expr->head.file;
    lit->head.head.flags = expr->head.flags;
    if (big) lit->as.flags |= VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER;
    lit->head.type = expr->type;
    return (AstExpr *)lit;
}

TypeTuple *make_tuple_type_from_expression_list(Typer *typer, DynamicArray exprs) {
    TypeTuple *tuple      = ast_allocate(typer->parser, sizeof(TypeTuple));
    tuple->head.head.kind = AST_TYPE;
    tuple->head.kind      = TYPE_TUPLE;
    tuple->types          = da_init(exprs.count, sizeof(Type *));

    int size = 0;
    for (int i = 0; i < exprs.count; i++) {
        Type *expr_type = ((AstExpr **)exprs.items)[i]->type;

        // Flatten out inner tuple types
        if (expr_type->kind == TYPE_TUPLE) {
            TypeTuple *inner_tuple = (TypeTuple *) expr_type;
            for (int j = 0; j < inner_tuple->types.count; j++) {
                Type *inner_type = ((Type **)inner_tuple->types.items)[j];
                da_append(&tuple->types, inner_type);
            }
        } else {
            da_append(&tuple->types, expr_type);
        }

        size += expr_type->size;
    }
    tuple->head.size = size;

    return tuple;
}

TypeTuple *make_tuple_type_from_type_list(Typer *typer, DynamicArray types) {
    TypeTuple *tuple       = ast_allocate(typer->parser, sizeof(TypeTuple));
    tuple->head.head.kind  = AST_TYPE;
    tuple->head.head.file  = ((Type **)types.items)[0]->head.file;
    tuple->head.head.start = ((Type **)types.items)[0]->head.start;
    tuple->head.head.end   = ((Type **)types.items)[types.count - 1]->head.end;
    tuple->head.kind       = TYPE_TUPLE;
    tuple->types           = da_init(types.count, sizeof(Type *));

    int size = 0;
    for (int i = 0; i < types.count; i++) {
        Type *type = ((Type **)types.items)[i];
        da_append(&tuple->types, type);
        size += type->size;
    }
    tuple->head.size = size;

    return tuple;
}

void reserve_space_for_runtime_any_value(Typer *typer, Type *value_type) {
    if (typer->enclosing_function == NULL) return; // e.g a global variable 'a: any = ...', which is an error as it isn't constant

    // 16 bytes for preserving the destination address + value across a function call
    reserve_temporary_storage(typer->enclosing_function, 16);

    // Reserve space for copying the value on the stack. The type descriptor is a constant, see type_info_global() in ir_lower.c
    reserve_local_storage(typer->enclosing_function, value_type->size);
}

//
// Read-only self
//
// In a 'method' declared inside a struct (not a 'method *'), 'self' is a pointer under the hood, but nothing may be changed through it.
// It is shallow: only the struct itself is read-only, not what its members point to, e.g the elements of a dynamic array member
//

// Returns the method if the expression is its read-only 'self'
AstFunctionDefn *readonly_self_method(Typer *typer, AstExpr *expr) {
    if (!is_literal_identifier(expr)) return NULL;

    AstIdentifier *ident = ((AstLiteral *)expr)->as.value.identifier.resolved_identifier;
    if (ident == NULL) return NULL;

    AstFunctionDefn *func = typer->enclosing_function;
    if (func && (func->self_struct || func->extend_of) && !func->self_is_mutable && func->parameters.count > 0 && ((AstIdentifier **)func->parameters.items)[0] == ident) {
        return func;
    }
    return NULL;
}

// Returns the method if the place is a part of its read-only 'self' e.g self.count, self.pos.x, *self or self.items[i] when items is a fixed size array.
// Places reached through a pointer, like self.next.value or the elements of a dynamic array, are not a part of self
AstFunctionDefn *readonly_self_place(Typer *typer, AstExpr *expr) {
    switch (expr->head.kind) {
    case AST_MEMBER_ACCESS: {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        if (ma->access_kind != MEMBER_ACCESS_STRUCT_MEMBER) return NULL;

        AstFunctionDefn *method = readonly_self_method(typer, ma->left);
        if (method) return method; // e.g self.count

        if (ma->left->type && ma->left->type->kind == TYPE_POINTER) return NULL; // e.g self.next.value
        return readonly_self_place(typer, ma->left);                           // e.g self.pos.x or self.items.count
    }
    case AST_ARRAY_ACCESS: {
        AstArrayAccess *access = (AstArrayAccess *)expr;
        Type *type = access->left->type;
        if (type && type->kind == TYPE_ARRAY && ((TypeArray *)type)->array_kind == ARRAY_FIXED) {
            return readonly_self_place(typer, access->left); // The elements of a fixed size array are inside the struct
        }
        return NULL;
    }
    case AST_UNARY: {
        AstUnary *unary = (AstUnary *)expr;
        if (unary->operator == OP_POINTER_DEREFERENCE) return readonly_self_method(typer, unary->expr); // *self
        return NULL;
    }
    default:
        return NULL;
    }
}

void append_place_text(StringBuilder *sb, AstExpr *expr) {
    switch (expr->head.kind) {
    case AST_LITERAL:
        if (is_literal_identifier(expr)) sb_append(sb, "%s", ((AstLiteral *)expr)->as.value.identifier.name);
        else                             sb_append(sb, "...");
        return;
    case AST_MEMBER_ACCESS: {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        append_place_text(sb, ma->left);
        sb_append(sb, ".");
        append_place_text(sb, ma->right);
        return;
    }
    case AST_ARRAY_ACCESS:
        append_place_text(sb, ((AstArrayAccess *)expr)->left);
        sb_append(sb, "[...]");
        return;
    case AST_UNARY:
        sb_append(sb, ((AstUnary *)expr)->operator == OP_ADDRESS_OF ? "&" : "*");
        append_place_text(sb, ((AstUnary *)expr)->expr);
        return;
    default:
        sb_append(sb, "...");
        return;
    }
}

void report_readonly_self(Typer *typer, Ast *at, AstFunctionDefn *method, const char *action, AstExpr *place) {
    StringBuilder sb = sb_init(32);
    append_place_text(&sb, place);
    char *place_text = sb_to_string(&sb);

    char *struct_name = method->self_struct ? method->self_struct->identifier->name : method->extend_of->type_name;
    char *method_name = method->identifier->name;
    report_error_ast(typer->parser, LABEL_ERROR, at, "Cannot %s %s in the non-mutating method %s.%s", action, place_text, struct_name, method_name);
    report_error_ast(typer->parser, LABEL_HINT, NULL, "self is read-only in this method. Declare it with a '*' to be able to change self e.g %s :: * (...)", method_name);
}

// Returns true if calling the method can change its receiver
bool method_can_change_receiver(AstFunctionDefn *method) {
    if (method->self_struct || method->extend_of) return method->self_is_mutable;

    AstIdentifier *receiver = method->receiver ? method->receiver : ((AstIdentifier **)method->parameters.items)[0];
    return receiver->type && receiver->type->kind == TYPE_POINTER;
}

// Reports an error if a private declaration is used outside of its namespace (or file, if it has no namespace)
bool report_if_not_visible(Typer *typer, AstIdentifier *ident, Ast *site) {
    if (!(ident->flags & IDENTIFIER_IS_PRIVATE)) return true;

    AstFile *from = typer->current_file;
    AstFile *decl = ident->head.file;
    bool visible = decl == from || (decl && from && decl->ns && decl->ns == from->ns);
    if (visible) return true;

    if (decl && decl->ns) report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is private to the namespace '%s'", ident->name, decl->ns->name);
    else                  report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is private to its file", ident->name);
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)ident, "Here is the declaration of '%s'", ident->name);
    return false;
}

// The file that declares the type of a method's receiver, or NULL for the types of the language, e.g int and string
static AstFile *receiver_type_file(AstFunctionDefn *method) {
    if (method->parameters.count == 0) return NULL;
    Type *type = ((AstIdentifier **)method->parameters.items)[0]->type;
    if (type && type->kind == TYPE_POINTER) type = ((TypePointer *)type)->pointer_to;
    if (type == NULL) return NULL;
    if (type->newtype) return type->newtype->head.file;
    if (type->kind == TYPE_STRUCT) {
        AstStruct *node = ((TypeStruct *)type)->node;
        if (node && node->generic_struct) node = node->generic_struct;
        return node ? node->head.file : NULL;
    }
    if (type->kind == TYPE_ENUM) {
        AstIdentifier *ident = ((TypeEnum *)type)->identifier;
        return ident ? ident->head.file : NULL;
    }
    return NULL;
}

// Two files in the same namespace, or the same file when it is in none
static bool same_home(AstFile *a, AstFile *b) {
    a = declaring_file(a);
    b = declaring_file(b);
    return a == b || (a && b && a->ns && a->ns == b->ns);
}

// If the file sees the declarations of the other: they are in the same namespace, or it imports or uses that namespace
// (or the file, when it is in none)
static bool file_sees(AstFile *file, AstFile *other) {
    file  = declaring_file(file);
    other = declaring_file(other);
    if (same_home(file, other)) return true;
    for (int i = 0; i < file->imports.count; i++) {
        AstImport *import = ((AstImport **)file->imports.items)[i];
        if (import->failed) continue;
        if (other->ns && import->ns == other->ns) return true;
        if (!other->ns && import->imported_file == other) return true;
    }
    return false;
}

// A method declared with its type, in the same namespace, can be called wherever the type is. One that another
// namespace declares, e.g 'xz :: method (v: raylib.Vector3)' in a namespace game, is an extension of the type: it is
// called where that namespace is seen, in its own files and the files that import or use it. The prelude's methods
// are seen everywhere
// A @static function of an extend block is seen like a method of one: in its own file and the files that import or use
// it, or its namespace, or everywhere when it is declared with its type or by the prelude
static bool report_if_extend_static_not_seen(Typer *typer, AstIdentifier *ident, AstStruct *type, Ast *site) {
    AstFile *declared = ident->head.file;
    AstFile *from     = typer->current_file;
    if (declared == NULL || from == NULL || is_prelude_identifier(typer, ident)) return true;
    if (type && same_home(type->head.file, declared)) return true;
    if (file_sees(from, declared)) return true;

    const char *type_name = type && type->identifier ? type->identifier->name : "the type";
    if (declared->ns) {
        report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is a function that the namespace '%s' gives %s, so it is only seen where '%s' is",
                         ident->name, declared->ns->name, type_name, declared->ns->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Import the namespace, e.g 'import %s;'", declared->ns->name);
    } else {
        report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is a function that %s gives %s, so it is only seen in that file and the files that import it",
                         ident->name, declared->absolute_path, type_name);
    }
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)ident, "Here is the function");
    return false;
}

bool report_if_extension_not_seen(Typer *typer, AstFunctionDefn *method, Ast *site) {
    AstFunctionDefn *declared = method->generic_function ? method->generic_function : method;
    AstFile *method_file = declared->head.head.file;
    AstFile *from        = typer->current_file;
    if (method_file == NULL || from == NULL || declared->identifier == NULL) return true;
    if (is_prelude_identifier(typer, declared->identifier)) return true;

    // A method written inside its struct is declared with its type, also one of a generic struct, whose receiver is
    // then the type of the generic struct, e.g *Table<T>, which has no file of its own (receiver_type_file)
    AstStruct *own = declared->self_struct;
    if (own && own->generic_struct) own = own->generic_struct;
    if (own && same_home(own->head.file, method_file)) return true;

    AstFile *type_file = receiver_type_file(declared);
    if (type_file && same_home(type_file, method_file)) return true;   // Declared with its type
    if (file_sees(from, method_file)) return true;

    const char *type_name = type_to_str(((AstIdentifier **)declared->parameters.items)[0]->type);
    if (method_file->ns) {
        report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is a method that the namespace '%s' gives %s, so it is only seen where '%s' is",
                         declared->identifier->name, method_file->ns->name, type_name, method_file->ns->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Import the namespace, e.g 'import %s;'. A method declared with its type, in the same namespace, is seen wherever the type is", method_file->ns->name);
    } else {
        report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is a method that %s gives %s, so it is only seen in that file and the files that import it",
                         declared->identifier->name, method_file->absolute_path, type_name);
    }
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)declared->identifier, "Here is the method");
    return false;
}

// Warns about the use of a @deprecated declaration
void report_if_deprecated(Typer *typer, AstIdentifier *ident, Ast *site) {
    AstIdentifier *decl = ident->imported_from ? ident->imported_from : ident;
    if (!(decl->flags & IDENTIFIER_IS_DEPRECATED)) return;

    if (decl->deprecated_message) report_error_ast(typer->parser, LABEL_WARNING, site, "'%s' is deprecated: %s", decl->name, decl->deprecated_message);
    else                          report_error_ast(typer->parser, LABEL_WARNING, site, "'%s' is deprecated", decl->name);
}

// The private struct or enum in a type e.g the Slot of *[]Slot, or NULL
AstIdentifier *private_type_in(Type *type) {
    switch (type->kind) {
    case TYPE_STRUCT: {
        AstIdentifier *ident = ((TypeStruct *)type)->identifier;
        if (ident && (ident->flags & IDENTIFIER_IS_PRIVATE)) return ident;
        AstStruct *node = ((TypeStruct *)type)->node;
        if (node && node->generic_struct) {
            for (int i = 0; i < node->type_args.count; i++) {
                AstIdentifier *inner = private_type_in(((Type **)node->type_args.items)[i]);
                if (inner) return inner;
            }
        }
        return NULL;
    }
    case TYPE_ENUM: {
        AstIdentifier *ident = ((TypeEnum *)type)->identifier;
        return ident && (ident->flags & IDENTIFIER_IS_PRIVATE) ? ident : NULL;
    }
    case TYPE_POINTER:  return private_type_in(((TypePointer *)type)->pointer_to);
    case TYPE_ARRAY:    return private_type_in(((TypeArray *)type)->elem_type);
    case TYPE_VARIADIC: return private_type_in(((TypeVariadic *)type)->type);
    default:            return NULL;
    }
}

// A public function cannot take or return a private type, as the callers can't name it
bool check_no_private_types_in_signature(Typer *typer, AstFunctionDefn *func_defn) {
    if (func_defn->is_lambda || func_defn->identifier == NULL) return true;
    if (func_defn->identifier->flags & IDENTIFIER_IS_PRIVATE) return true;
    if (func_defn->generic_function) return true; // An instance, e.g List<T>.add for a private T of the namespace that uses it

    for (int i = func_defn->is_method ? 1 : 0; i < func_defn->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[i];
        AstIdentifier *hidden = private_type_in(param->type);
        if (hidden) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)param->decl, "The public function '%s' takes the private type '%s'", func_defn->identifier->name, hidden->name);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)hidden, "Here is the declaration of '%s'", hidden->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Make the function @private too, or the type public");
            return false;
        }
    }
    for (int i = 0; i < func_defn->return_types.count; i++) {
        Type *type = ((Type **)func_defn->return_types.items)[i];
        AstIdentifier *hidden = private_type_in(type);
        if (hidden) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func_defn->identifier, "The public function '%s' returns the private type '%s'", func_defn->identifier->name, hidden->name);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)hidden, "Here is the declaration of '%s'", hidden->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Make the function @private too, or the type public");
            return false;
        }
    }
    return true;
}

// Collects the names of a qualified name e.g [game, physics, Body] for game.physics.Body. Returns false if it is not only names
bool collect_qualified_names(AstExpr *expr, char **names, int *count, int max) {
    if (expr->head.kind == AST_LITERAL && ((AstLiteral *)expr)->kind == LITERAL_IDENTIFIER) {
        if (*count >= max) return false;
        names[(*count)++] = ((AstLiteral *)expr)->as.value.identifier.name;
        return true;
    }
    if (expr->head.kind == AST_MEMBER_ACCESS) {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        if (!collect_qualified_names(ma->left, names, count, max)) return false;
        return collect_qualified_names(ma->right, names, count, max);
    }
    return false;
}

// The namespace that a list of names refers to e.g [m] with 'import math as m;', or [game, physics]. NULL if it is not a namespace
Namespace *namespace_of_names(Typer *typer, char **names, int count) {
    AstIdentifier *first = lookup_from_scope(typer->parser, typer->current_scope, names[0]);
    if (first && !(first->flags & IDENTIFIER_IS_NAMESPACE)) return NULL; // A name in scope wins over a namespace with the same name

    StringBuilder sb = sb_init(32);
    sb_append(&sb, "%s", first ? first->ns->name : names[0]);
    for (int i = 1; i < count; i++) sb_append(&sb, ".%s", names[i]);
    char *path = sb_to_string(&sb);
    return find_namespace(typer->parser, path);
}

// Returns the declaration of a qualified name e.g math.sin or m.Vec2, or NULL if the expression is not one.
// Sets 'failed' if it is a qualified name, but there is an error
AstIdentifier *resolve_qualified_name(Typer *typer, AstExpr *expr, bool *failed) {
    *failed = false;

    char *names[16];
    int   count = 0;
    if (!collect_qualified_names(expr, names, &count, 16) || count < 2) return NULL;

    Namespace *ns = namespace_of_names(typer, names, count - 1);
    if (ns == NULL) return NULL;

    AstIdentifier *ident = find_namespace_declaration(ns, names[count - 1]);
    if (ident == NULL) {
        if (!is_poisoned_name(typer->parser, names[count - 1])) report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "'%s' is not declared in the namespace '%s'", names[count - 1], ns->name);
        *failed = true;
        return NULL;
    }
    if (!report_if_not_visible(typer, ident, (Ast *)expr)) {
        *failed = true;
        return NULL;
    }

    // e.g math.sqrt is a use of the namespace math and of its sqrt
    if (expr->head.kind == AST_MEMBER_ACCESS) {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        index_identifier_use((Ast *)ma->right, ident);
        index_namespace_use((Ast *)ma->left, ma->left->head.start, ma->left->head.end, ns, names[count - 2]);
    }
    return ident;
}

// Looks up the name of a type, which can be qualified e.g Vec2, m.Vec2 or game.physics.Body
AstIdentifier *lookup_type_identifier(Typer *typer, char *name, Ast *site) {
    if (strchr(name, '.') == NULL) {
        return lookup_from_scope(typer->parser, typer->current_scope, name);
    }

    char *copy = strdup(name);
    char *names[16];
    int   count = 0;
    for (char *part = strtok(copy, "."); part && count < 16; part = strtok(NULL, ".")) names[count++] = part;

    Namespace *ns = namespace_of_names(typer, names, count - 1);
    if (ns == NULL) {
        if (!is_poisoned_name(typer->parser, names[0])) report_error_ast(typer->parser, LABEL_ERROR, site, "Unknown namespace in the type '%s'", name);
        free(copy);
        return NULL;
    }

    AstIdentifier *ident = find_namespace_declaration(ns, names[count - 1]);
    if (ident == NULL) {
        if (!is_poisoned_name(typer->parser, names[count - 1])) report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is not declared in the namespace '%s'", names[count - 1], ns->name);
        return NULL;
    }
    if (!report_if_not_visible(typer, ident, site)) return NULL;
    return ident;
}

// An identifier expression that already knows its declaration e.g the 'sin' of math.sin
AstLiteral *make_resolved_identifier_literal(Typer *typer, AstIdentifier *ident, Ast *at) {
    AstLiteral *literal = ast_allocate(typer->parser, sizeof(AstLiteral));
    literal->head.head       = *at;
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->kind            = LITERAL_IDENTIFIER;
    literal->as.value.identifier.name   = ident->name;
    literal->as.value.identifier.length = (int)strlen(ident->name);
    literal->as.value.identifier.resolved_identifier = ident;
    return literal;
}

// The name a type is told apart by: the namespace is a part of the name of structs and enums e.g "raylib.Color"
char *type_identity(Type *type) {
    if (type->newtype) return qualified_declaration_name(type->newtype);
    switch (type->kind) {
    case TYPE_STRUCT:
        if (((TypeStruct *)type)->local_identity) return ((TypeStruct *)type)->local_identity;
        return ((TypeStruct *)type)->qualified_name ? ((TypeStruct *)type)->qualified_name : type->name;
    case TYPE_ENUM:
        if (((TypeEnum *)type)->local_identity) return ((TypeEnum *)type)->local_identity;
        return ((TypeEnum *)type)->qualified_name   ? ((TypeEnum *)type)->qualified_name   : type->name;
    case TYPE_POINTER: {
        StringBuilder sb = sb_init(32);
        sb_append(&sb, "*%s", type_identity(((TypePointer *)type)->pointer_to));
        return sb_to_string(&sb);
    }
    case TYPE_ARRAY: {
        TypeArray *array = (TypeArray *)type;
        StringBuilder sb = sb_init(32);
        if (array->array_kind == ARRAY_FIXED)        sb_append(&sb, "[%lld]%s", array->capacity, type_identity(array->elem_type));
        else if (array->array_kind == ARRAY_SLICE)   sb_append(&sb, "[]%s", type_identity(array->elem_type));
        else                                         sb_append(&sb, "[..]%s", type_identity(array->elem_type));
        return sb_to_string(&sb);
    }
    default:
        return type_to_str(type);
    }
}

// Returns true if the identifier names a type e.g a struct, an enum, a type alias or a type parameter bound in an instance
bool identifier_is_type(AstIdentifier *ident) {
    return ident->flags & (IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_TYPE_ALIAS);
}

// Checks the declaration of an identifier from where it is declared, if it has not been checked yet e.g a type alias declared further down
bool check_declaration_of(Typer *typer, AstIdentifier *ident) {
    if (ident->decl == NULL || (ident->decl->head.flags & AST_FLAG_IS_TYPE_CHECKED)) return true;
    if (ident->decl->head.flags & AST_FLAG_HAS_ERRORS) return ident->type != NULL && !is_poisoned(ident); // Reported when it was checked

    Typer saved_state = *typer;
    typer->current_scope = ident->scope ? ident->scope : typer->current_scope;
    typer->current_file  = ident->head.file ? ident->head.file : typer->current_file;

    // A declaration at the top of a file is not inside the function that uses it, e.g a global variable
    AstBlock *file_scope = ident->head.file ? ident->head.file->scope : NULL;
    bool is_operator = ident->decl->values.count == 1 && ((AstExpr **)ident->decl->values.items)[0]->head.kind == AST_FUNCTION_DEFN &&
                       ((AstFunctionDefn **)ident->decl->values.items)[0]->operator_token != 0; // Not in a scope, see parse_operator_declaration()
    if (file_scope && (is_operator || find_identifier_in_scope(file_scope, ident->name) == ident)) {
        typer->current_scope      = file_scope;
        typer->enclosing_function = NULL;
    }

    // Its value uses it, e.g 'Named :: [Named{"ada"}];' above a struct Named (a constant and a type of the same name),
    // or 'A :: B; B :: A;'. Checking it again would never end
    if (ident->decl->head.flags & AST_FLAG_DECL_IN_PROGRESS) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ident, "'%s' is used in its own value", ident->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "If another declaration has the name '%s' too, e.g a type, give one of them another name", ident->name);
        typer_restore_state(typer, saved_state);
        return false;
    }

    ident->decl->head.flags |= AST_FLAG_DECL_IN_PROGRESS;
    bool ok = check_declaration(typer, ident->decl);
    ident->decl->head.flags &= ~AST_FLAG_DECL_IN_PROGRESS;
    if (!ok) poison_declaration(typer->parser, ident->decl);

    DynamicArray stack = typer->enclosing_function_stack; // Might have been reallocated while checking
    typer_restore_state(typer, saved_state);
    typer->enclosing_function_stack = stack;
    typer->inside_declaration       = saved_state.inside_declaration;
    return ok;
}

// The name of a declaration with its namespace, e.g physics.Meters, which tells types of different namespaces apart
static char *qualified_declaration_name(AstIdentifier *ident) {
    AstFile *file = ident->head.file;
    if (!file || !file->ns) return ident->name;
    StringBuilder sb = sb_init(32);
    sb_append(&sb, "%s.%s", file->ns->name, ident->name);
    return sb_to_string(&sb);
}

// A newtype e.g 'Meters :: newtype f64;'. It is a copy of the type it is made of, so it has its size and kind, and the
// backend sees an f64, but its identity is the name that declares it: a Meters is only equal to a Meters. A newtype of a
// struct has the members of the struct, but none of its methods or constants: it gets methods of its own
Type *make_newtype(Typer *typer, Type *base, AstIdentifier *ident) {
    Parser *parser = typer->parser;
    size_t size = 0;
    switch (base->kind) {
    case TYPE_BOOL:
    case TYPE_INTEGER:
    case TYPE_FLOAT:   size = sizeof(TypePrimitive); break;
    case TYPE_STRING:  size = sizeof(TypeString);    break;
    case TYPE_POINTER: size = sizeof(TypePointer);   break;
    case TYPE_ARRAY:   size = sizeof(TypeArray);     break;
    case TYPE_ENUM:    size = sizeof(TypeEnum);      break;
    case TYPE_STRUCT:  size = sizeof(TypeStruct);    break;
    default:
        report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "A newtype can't be made of %s", type_to_str(base));
        report_error_ast(parser, LABEL_HINT, NULL, "A newtype is made of a number, a bool, a string, a pointer, an array, an enum or a struct, e.g %s :: newtype f64;", ident->name);
        return NULL;
    }
    if (base->kind == TYPE_STRUCT && (((TypeStruct *)base)->node->is_interface || ((TypeStruct *)base)->node->is_union)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "A newtype can't be made of the %s %s", ((TypeStruct *)base)->node->is_interface ? "interface" : "union", type_to_str(base));
        return NULL;
    }

    Type *type = type_alloc(&parser->type_table, size);
    memcpy(type, base, size);
    type->head            = ident->head;
    type->head.kind       = AST_TYPE;
    type->newtype         = ident;
    type->newtype_methods = NULL;
    type->newtype_base    = base;

    if (base->kind == TYPE_STRUCT) {
        // Its own struct, with the members of the base, and methods and constants of its own
        TypeStruct *struct_type = (TypeStruct *)type;
        AstStruct  *node        = ast_allocate(parser, sizeof(AstStruct));
        memcpy(node, struct_type->node, sizeof(AstStruct));
        node->identifier     = ident;
        node->methods        = make_empty_struct_scope(parser, node);
        node->static_members = make_empty_struct_scope(parser, node);
        node->static_members->parent = struct_type->node->static_members ? struct_type->node->static_members->parent : NULL;
        node->inside_methods = da_init(1, sizeof(AstDeclaration *));
        node->generic_struct = NULL;
        struct_type->node           = node;
        struct_type->identifier     = ident;
        struct_type->head.name      = ident->name;
        struct_type->qualified_name = qualified_declaration_name(ident);
    }
    if (base->kind == TYPE_ENUM) {
        TypeEnum *enum_type = (TypeEnum *)type;
        enum_type->identifier     = ident;
        enum_type->head.name      = ident->name;
        enum_type->qualified_name = qualified_declaration_name(ident);
        enum_type->method_holder  = NULL;
    }
    return type;
}

// Type aliases e.g Byte :: u8; or IntList :: List<int>; An alias is the same type as the type it names
bool check_type_alias(Typer *typer, AstDeclaration *decl) {
    AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[0];

    if (decl->head.flags & AST_FLAG_IS_BEING_CHECKED) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ident, "Type alias '%s' refers to itself", ident->name);
        return false;
    }

    decl->head.flags |= AST_FLAG_IS_BEING_CHECKED;
    Type *type = resolve_type(typer, decl->type);
    decl->head.flags &= ~AST_FLAG_IS_BEING_CHECKED;
    if (!type) return false;

    if (decl->flags & DECLARATION_NEWTYPE) {
        type = make_newtype(typer, type, ident);
        if (!type) return false;
    }

    decl->type   = type;
    ident->type  = type;
    ident->flags |= IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_TYPE_ALIAS;
    decl->head.flags  |= AST_FLAG_IS_TYPE_CHECKED;
    ident->head.flags |= AST_FLAG_IS_TYPE_CHECKED;

    // The methods of the newtype that were seen before it was resolved
    if (decl->flags & DECLARATION_NEWTYPE) {
        for (int i = 0; i < typer->pending_newtype_methods.count; i++) {
            PendingNewtypeMethod *pending = &((PendingNewtypeMethod *)typer->pending_newtype_methods.items)[i];
            if (pending->newtype != ident) continue;
            PendingNewtypeMethod method = *pending;
            da_remove(&typer->pending_newtype_methods, i);
            i -= 1;
            AstFile *file = typer->current_file;
            typer->current_file = method.file;
            register_method_early(typer, method.file, method.decl);
            typer->current_file = file;
        }
    }
    return true;
}

bool check_declaration(Typer *typer, AstDeclaration *decl) {
    if (decl->head.flags & AST_FLAG_IS_TYPE_CHECKED) {
        return true;
    }

    // 'Alias :: Point;' names a type if Point is a type, otherwise it is a normal constant e.g 'B :: A;' where 'A :: 5;'
    if ((decl->flags & DECLARATION_CONSTANT) && !(decl->flags & DECLARATION_TYPE_ALIAS) && decl->idents.count == 1 && decl->values.count == 1) {
        AstExpr *value = ((AstExpr **)decl->values.items)[0];
        if (is_literal_identifier(value)) {
            AstIdentifier *named = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)value)->as.value.identifier.name);
            if (named && identifier_is_type(named)) {
                Type *type_name = type_alloc(&typer->parser->type_table, sizeof(Type));
                type_name->head      = value->head;
                type_name->head.kind = AST_TYPE;
                type_name->kind      = TYPE_NAME;
                type_name->name      = named->name;

                AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[0];
                decl->flags |= DECLARATION_TYPE_ALIAS;
                decl->type   = type_name;
                ident->flags |= IDENTIFIER_IS_TYPE_ALIAS;
            }
        }
    }

    if (decl->flags & DECLARATION_TYPE_ALIAS) {
        return check_type_alias(typer, decl);
    }

    // A variable of a function, which is warned about when its value is never used. See warn_unused_locals()
    if (typer->enclosing_function && !(decl->flags & (DECLARATION_CONSTANT | DECLARATION_IS_FUNCTION_PARAMETER | DECLARATION_IS_COMPILER_GENERATED | DECLARATION_IS_STRUCT_MEMBER)) &&
        !(decl->head.flags & AST_FLAG_COMPILER_GENERATED)) {
        if (typer->function_locals.capacity == 0) typer->function_locals = da_init(64, sizeof(AstIdentifier *));
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            da_append(&typer->function_locals, ident);
        }
    }

    typer->inside_declaration = decl;

    if (decl->flags & DECLARATION_TYPED) {
        Type *resolved_type = resolve_type(typer, decl->type);
        if (!resolved_type) return false;

        decl->type = resolved_type;
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            ident->type = resolved_type;
        }
        
        for (int i = 0; i < decl->values.count; i++) {
            AstExpr **value_ptr = &((AstExpr **)decl->values.items)[i];
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            AstExpr *value = *value_ptr;

            Type *resolved = check_expression(typer, value, decl->type);
            if (!resolved) return false;

            if (!types_are_equal(decl->type, value->type)) {
                AstExpr *slice = collection_as_slice(typer, value, decl->type);
                if (slice) {
                    *value_ptr = slice;
                    value = slice;
                }
            }

            if (decl->type->kind == TYPE_ANY && value->type->kind != TYPE_ANY) {
                AstCast *any_cast = generate_cast_to_any(typer, value);
                if (!any_cast) return false;
                *value_ptr = (AstExpr *) any_cast;
                value = (AstExpr *) any_cast;
            }

            // An untyped number, e.g a constant, becomes the number type of the declaration if it fits
            bool untyped_fits = is_untyped_type(value->type) && value->type->kind == TYPE_INTEGER && (decl->type->kind == TYPE_INTEGER || decl->type->kind == TYPE_FLOAT);
            if (untyped_fits && !leads_to_integer_overflow(typer, decl->type, value)) return false;

            if (!untyped_fits && !value_fits(decl->type, value->type)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(value), "Type mismatch. '%s' is said to be of type %s, but expression is of type %s. ", ident->name, type_to_str(decl->type), type_to_str(value->type));
                explain_interface_mismatch(typer, decl->type, value->type, value);
                hint_optional_unwrap(typer, decl->type, value->type);
                hint_error_embed(typer, decl->type, value->type);
                return false;
            }
        }

    }
    else if (decl->flags & DECLARATION_TYPED_NO_EXPR) {
        Type *resolved_type = resolve_type(typer, decl->type);
        if (!resolved_type) return false;

        decl->type = resolved_type;
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            ident->type = resolved_type;
        }
    }
    else if (decl->flags & DECLARATION_INFER) {
        int ident_index = 0;
        for (int i = 0; i < decl->values.count; i++) {
            AstExpr *value = ((AstExpr **)decl->values.items)[i];
            typer->wants_all_results = decl->idents.count > decl->values.count; // e.g text, err := os.readFile(path)
            Type *expr_type = check_expression(typer, value, NULL);
            if (!expr_type) return false;

            // All but the error are taken, so the error is thrown, e.g 'post, found := conn.queryOne<Post>(sql)' of
            // (Post, bool, error)
            bool in_tree = typer->enclosing_function && typer->enclosing_function->is_code_lambda;
            if (decl->values.count == 1 && expr_type->kind == TYPE_TUPLE && value->head.kind == AST_FUNCTION_CALL && !in_tree &&
                ((TypeTuple *)expr_type)->types.count == decl->idents.count + 1) {
                Type *rest = throw_error_result(typer, (AstFunctionCall *)value, (TypeTuple *)expr_type);
                if (rest) {
                    value->type = rest;
                    expr_type = rest;
                }
            }

            if (expr_type->kind == TYPE_TUPLE) {
                TypeTuple *tuple_type = (TypeTuple *) expr_type;
                for (int j = 0; j < tuple_type->types.count; j++) {
                    Type *type = ((Type **)tuple_type->types.items)[j];

                    ident_index = i + j;
                    if (ident_index > decl->idents.count - 1) {
                        goto check_identifiers_vs_values;
                    }

                    AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[ident_index];
                    ident->type = type;
                }

                // Skip the next identifiers as we've already checked them
                ident_index += tuple_type->types.count - 1;
            } else {
                AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[ident_index];
                ident->type = expr_type;
                ident_index += 1;
            }
        }

        if (decl->values.count > 1) {
            decl->type = (Type *) make_tuple_type_from_expression_list(typer, decl->values);
        } else {
            decl->type = ((AstExpr **)decl->values.items)[0]->type;
        }
    }
    else if (decl->flags & DECLARATION_CONSTANT) {
        for (int i = 0; i < decl->values.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];

            AstExpr **value_ptr = &((AstExpr **)decl->values.items)[i];
            AstExpr *value = *value_ptr;
            Type *expr_type = check_expression(typer, value, NULL);
            if (!expr_type) return false;
            if (value->head.kind == AST_RUN && value->replacement) {   // N :: eval f() is the constant of its value
                value = *value_ptr = value->replacement;
            }

            ident->type = expr_type;
            fold_type_descriptor_reads(typer, value_ptr);   // e.g N :: Color.type.values.count;
            value = *value_ptr;

            AstExpr *const_expr = simplify_expression(typer->const_evaluator, typer->current_scope, value);
            if (const_expr == NULL) {
                return false;
            }
            if (const_expr->head.kind == AST_LITERAL) {
                // Swap out the current expression for the simplified expression
                // @Speed? @Note - We might in the future cleanup the already allocated expression tree as its no longer needed after this swap.
                //                 We might be taking many cache misses if we leave big gaps in the allocated ast nodes, so something like packing the ast nodes could be
                //                 a thing?
                // The folded value keeps the type of the expression, e.g Minute :: 60 * Second is an i64 when Second is
                if (const_expr != value && expr_type->kind == TYPE_INTEGER && !is_untyped_type(expr_type)) const_expr->type = expr_type;
                *value_ptr = const_expr;
            }
            else if (const_expr->head.kind == AST_FUNCTION_DEFN) {
                *value_ptr = const_expr;
            }
            else if (const_expr->head.kind == AST_RUN) {
                *value_ptr = const_expr; // A value from the interpreter (AstRun.value)
            }
            else if (const_expr->head.kind == AST_STRUCT_LITERAL) {
                // Do nothing as we don't fold inner structs
                *value_ptr = const_expr;
            }
            else if (const_expr->head.kind == AST_ARRAY_LITERAL) {
                // Do nothing as we don't fold inner structs
                *value_ptr = const_expr;
            }
            else {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(value), "Constant declaration with a non-constant expression");
                if (value->head.kind == AST_FUNCTION_CALL) {
                    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(value), "Function calls are not yet allowed to act as a constant expression");
                }
                return false;
            }
        }

        if (decl->values.count > 1) {
            decl->type = (Type *) make_tuple_type_from_expression_list(typer, decl->values);
        } else {
            decl->type = ((AstExpr **)decl->values.items)[0]->type;
        }

        // The attribute values of a function, e.g @Route("/posts") getPosts :: (...). attributedFunctions() lists it
        for (int i = 0; i < decl->idents.count && i < decl->values.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            if (ident->attributes.count == 0) continue;
            AstExpr *value = ((AstExpr **)decl->values.items)[i];
            for (int j = 0; j < ident->attributes.count; j++) {
                AstStructLiteral *attribute = ((AstStructLiteral **)ident->attributes.items)[j];
                if (!attribute->head.type && !check_attribute_value(typer, attribute)) return false;
                // An attribute of the compiler, e.g compiler.CheckCalls, is used while compiling, so a generic function can have it
                if (value->head.kind == AST_FUNCTION_DEFN && is_generic_function((AstFunctionDefn *)value) && !is_compile_time_attribute(typer, attribute->head.type)) {
                    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)attribute, "A generic function can't have attribute values, as it is a function for each set of types");
                    return false;
                }
            }
        }
    }

    // A read-only self cannot be stored, as the pointer could be used to change self
    for (int i = 0; i < decl->values.count; i++) {
        AstExpr *value = ((AstExpr **)decl->values.items)[i];

        AstFunctionDefn *readonly = readonly_self_method(typer, value);
        if (readonly && value->type && value->type->kind == TYPE_POINTER) {
            report_readonly_self(typer, (Ast *)value, readonly, "store the pointer", value);
            report_error_ast(typer->parser, LABEL_NOTE, NULL, "It could be used to change self. Copy it with *self instead");
            return false;
        }
    }

    // Check for any void assignments
    if (decl->values.count > 0) {
        for (int i = 0, ident_index = 0; i < decl->values.count; i++, ident_index++) {
            AstExpr *value = ((AstExpr **)decl->values.items)[i];
    
            if (value->type->kind == TYPE_TUPLE) {
                TypeTuple *tuple_type = (TypeTuple *) value->type;
                ident_index += tuple_type->types.count - 1;
                continue;
            }
    
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[ident_index];
    
            if (ident->type->kind == TYPE_VOID) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(value), "Cannot assign variable to expression of type void", ident->name);
                return false;
            }
        }
    } else {
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];

            // A variant of a union without a value e.g 'empty;' has type void
            bool is_union_variant = (decl->flags & DECLARATION_IS_STRUCT_MEMBER) && typer->current_scope && typer->current_scope->belongs_to_struct && typer->current_scope->belongs_to_struct->is_union;
            if (ident->type->kind == TYPE_VOID && !is_union_variant) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ident->type), "Variables are not allowed to have type void");
                return false;
            }
        }
    }

    // Solidify any literals
    for (int i = 0, ident_index = 0; i < decl->values.count; i++, ident_index++) {
        AstExpr *value = ((AstExpr **)decl->values.items)[i];

        if (value->type->kind == TYPE_TUPLE) {
            // Value stems from a function call or something else, so nothing to solidify
            TypeTuple *tuple_type = (TypeTuple *) value->type;
            ident_index += tuple_type->types.count - 1;
            continue;
        }

        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[ident_index];

        if (is_untyped_type(value->type) && decl->flags & DECLARATION_INFER) {
            Type *solidified_type = solidify_untyped_expr(value, value->type);
            ident->type = solidified_type;
        }

    }

    // Check for value type overflow
    for (int i = 0; i < decl->values.count; i++) {
        AstExpr *value = ((AstExpr **)decl->values.items)[i];
        bool ok = leads_to_integer_overflow(typer, decl->type, value);
        if (!ok) return false;
    }

    // Check for 1-1 match between identifiers and values
check_identifiers_vs_values:
    if (!(decl->flags & DECLARATION_TYPED_NO_EXPR)) {
        int num_values = 0;
        for (int i = 0; i < decl->values.count; i++) {
            AstExpr *value = ((AstExpr **)decl->values.items)[i];
            
            if (value->type->kind == TYPE_TUPLE) {
                TypeTuple *tuple = (TypeTuple *) value->type;
                num_values += tuple->types.count;
            } else {
                num_values += 1;
            }
        }
        if (decl->idents.count > num_values) {
            AstIdentifier *extra_ident = ((AstIdentifier **)decl->idents.items)[decl->idents.count - 1];
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(extra_ident), "Assignment mismatch. Have %d %s and %d %s", decl->idents.count, (decl->head.flags & AST_FLAG_COMPILER_GENERATED) ? (decl->idents.count == 1 ? "place" : "places") : decl->idents.count == 1 ? "identifier" : "identifiers", num_values, num_values == 1 ? "value" : "values");
            return NULL;
        }
        if (decl->idents.count < num_values) {
            AstExpr *extra_expr = ((AstExpr **)decl->values.items)[decl->values.count - 1];
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(extra_expr), "Assignment mismatch. Have %d %s and %d %s", decl->idents.count, (decl->head.flags & AST_FLAG_COMPILER_GENERATED) ? (decl->idents.count == 1 ? "place" : "places") : decl->idents.count == 1 ? "identifier" : "identifiers", num_values, num_values == 1 ? "value" : "values");
            return NULL;
        }
    }

    // Set the value that each identifier corresponds to in the declaration
    for (int i = 0, ident_index = 0; i < decl->values.count; i++, ident_index++) {
        AstExpr *value = ((AstExpr **)decl->values.items)[i];

        if (value->type->kind == TYPE_TUPLE) {
            TypeTuple *tuple_type = (TypeTuple *) value->type;
            for (int j = 0; j < tuple_type->types.count; j++) {
                ident_index = i + j;
                AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[ident_index];

                ident->value = value;
            }
        }
        else {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[ident_index];
            ident->value = value;
        }
    }

    
    // Mark the identifiers and declaration as fully typechecked
    decl->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    for (int i = 0; i < decl->idents.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
        ident->flags |= IDENTIFIER_IS_RESOLVED;
        ident->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
        index_identifier(ident); // Also a declaration that is never used, e.g for hover
    }

    //
    // Do sizing of the declaration
    //
    if (decl->flags & (DECLARATION_IS_FUNCTION_PARAMETER | DECLARATION_IS_STRUCT_MEMBER)) {
        // Omit sizing the declaration as it is done at the call site
        return true;
    }

     if (decl->flags & DECLARATION_CONSTANT) {
        // Constants are not sized
        return true;
     }

    if (typer->enclosing_function != NULL) {
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            reserve_local_storage(typer->enclosing_function, ident->type->size);
        }

        return true;
    } else {
        // A global variable e.g 'count := 0;'. It lives in the data of the program, so its start value is written there when compiling
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            if (ident->type && ident->type->kind == TYPE_ANY) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ident, "A global variable can't be of type any yet");
                report_error_ast(typer->parser, LABEL_HINT, NULL, "Give it the type of its value, or make it a local variable");
                return false;
            }
        }
        for (int i = 0; i < decl->values.count; i++) {
            AstExpr *value = ((AstExpr **)decl->values.items)[i];
            if (!is_constant_value(value)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "The start value of a global variable must be known when compiling");
                report_error_ast(typer->parser, LABEL_HINT, NULL, "Use literals, enum values and constants, or give it its value in a function");
                return false;
            }
        }
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            ident->flags |= IDENTIFIER_IS_GLOBAL;
        }
        return true;
    }

    return true;
}

//
// Optionals: ?T is Optional<T> from std/prelude/collections/optional.sd
//

bool is_optional_type(Type *type) {
    return is_standard_collection(type, "Optional");
}

// An instance of the generic struct of the standard collections with the name, e.g List for a List<int>
bool is_standard_collection(Type *type, const char *name) {
    if (type == NULL || type->kind != TYPE_STRUCT) return false;
    AstStruct *node = ((TypeStruct *)type)->node;
    if (node == NULL || node->generic_struct == NULL) return false;
    AstStruct *generic = node->generic_struct;
    if (strcmp(generic->identifier->name, name) != 0) return false;

    // Only the one of the standard collections, the namespace collections of the prelude, not a struct of a program
    // that has the same name (a program can't add files to a namespace of the standard library)
    AstFile *file = generic->head.file;
    return file && file->ns && file->ns->is_standard && strcmp(file->ns->name, "collections") == 0;
}

Type *optional_inner_type(Type *type) {
    return ((Type **)((TypeStruct *)type)->node->type_args.items)[0];
}

int optional_present_offset(Type *type) {
    AstIdentifier *present = get_struct_member(((TypeStruct *)type)->node, "present");
    return present ? present->member_offset : 0;
}

static Type *optional_type_of(Typer *typer, Type *inner, Ast *site) {
    return (Type *)instantiate_standard_collection(typer, "Optional", inner, NULL, site);
}

// If the name, as written, is the generic struct of the standard collections, e.g Optional. A program's struct of that
// name, in its own namespace, is written with that namespace
static bool is_standard_collection_name(const char *name, const char *collection) {
    return name && strcmp(name, collection) == 0;
}

// The type of null
static bool is_null_type(Type *type) {
    return type->kind == TYPE_POINTER && ((TypePointer *)type)->pointer_to->kind == TYPE_VOID;
}

// A hint for a number given where a smaller one, or one of the other sign, is wanted, e.g an i64 where an int is wanted
static void hint_narrowing(Typer *typer, Type *wanted, Type *given) {
    if (is_void_pointer_to_typed(wanted, given)) {
        report_error_ast(typer->parser, LABEL_HINT, NULL, "A *void can point to anything, so it isn't converted by itself. Write 'p as %s' to say what the memory holds", type_to_str(wanted));
        return;
    }
    if (!wanted || !given || wanted->newtype || given->newtype) return;
    bool numbers = (wanted->kind == TYPE_INTEGER || wanted->kind == TYPE_FLOAT) && (given->kind == TYPE_INTEGER || given->kind == TYPE_FLOAT);
    if (!numbers || is_untyped_type(given)) return;
    const char *wanted_name = type_to_str(wanted);
    report_error_ast(typer->parser, LABEL_HINT, NULL, "A value of type %s doesn't always fit in %s, so it isn't converted by itself. Write 'x as %s' when it fits, or use %s",
        type_to_str(given), wanted_name, wanted_name, type_to_str(given));
}

// A hint for a ?T given where a T is wanted
static void hint_optional_unwrap(Typer *typer, Type *wanted, Type *given) {
    hint_narrowing(typer, wanted, given);
    if (wanted && given && is_optional_type(given) && !is_optional_type(wanted)) {
        report_error_ast(typer->parser, LABEL_HINT, NULL, "It may be empty. Use its value with x ?? fallback, x.valueOr(fallback), or x.value() after checking x.hasValue()");
    }
}

// The type given fits the type wanted, or the other way around, for an argument or a return value. Not for numbers,
// which only widen, e.g an i32 where an i64 is wanted: an i64 where an i32 is wanted needs 'as', as it may not fit.
// And a ?T never goes where a T is wanted, as it may be empty
// A *void where a pointer to a type is wanted, e.g 'post: *Post = memory;'. It takes 'as', which says what the memory
// holds: 'memory as *Post'. A *T where a *void is wanted, and null, are fine
static bool is_void_pointer_to_typed(Type *wanted, Type *given) {
    if (!wanted || !given || wanted->kind != TYPE_POINTER || given->kind != TYPE_POINTER) return false;
    if (given == (Type *)type_defn_null_ptr) return false;   // null itself, whose type is a *void too
    Type *to   = ((TypePointer *)wanted)->pointer_to;
    Type *from = ((TypePointer *)given)->pointer_to;
    return from->kind == TYPE_VOID && to->kind != TYPE_VOID;
}

// The value given can go where the wanted type is, e.g into a variable, a member or a parameter
bool value_fits(Type *wanted, Type *given) {
    if (is_void_pointer_to_typed(wanted, given)) return false;
    return types_are_equal(wanted, given);
}

bool types_fit_either_way(Type *wanted, Type *given) {
    if (is_void_pointer_to_typed(wanted, given)) return false;
    if (types_are_equal(wanted, given)) return true;
    if (is_primitive_type(wanted->kind) && is_primitive_type(given->kind) && !wanted->newtype && !given->newtype) return false;
    if (is_optional_type(given) && !is_optional_type(wanted)) return false;
    // Nor a *Inner where a *Outer is wanted, as not every Inner is in an Outer
    if (wanted->kind == TYPE_POINTER && given->kind == TYPE_POINTER) {
        Type *a = ((TypePointer *)wanted)->pointer_to, *b = ((TypePointer *)given)->pointer_to;
        if (a->kind == TYPE_STRUCT && b->kind == TYPE_STRUCT && strcmp(type_identity(a), type_identity(b)) != 0) return false;
    }
    return types_are_equal(given, wanted);
}

bool types_are_equal(Type *lhs, Type *rhs) {
    if (lhs->kind == TYPE_NAME || rhs->kind == TYPE_NAME) {
        if (errors_reported()) return false; // e.g the type of a member that has an error
        // Type names should have been resolved at this point
        assert(false && "Comparing an unresolved struct or enum in types_are_equal()"); 
    }
    // A pointer to a value of a type that has the methods of an interface, or null, where the interface is wanted. The
    // backend makes the interface value of the pointer and the table of the methods (convert_aggregate)
    // A value of an interface that implements the wanted one, e.g a Sequence<int> where an Iterable<int> is wanted
    if (is_interface_type(lhs) && is_interface_type(rhs) && lhs != rhs && strcmp(type_identity(lhs), type_identity(rhs)) != 0) {
        return is_sub_interface(active_typer, (TypeStruct *)rhs, (TypeStruct *)lhs);
    }
    if (is_interface_type(lhs) && !is_interface_type(rhs)) {
        if (is_null_type(rhs)) return true;
        return interface_mismatch(active_typer, (TypeStruct *) lhs, rhs, NULL, 0) == NULL;
    }

    // A T or null where a ?T is wanted. The backend wraps it (convert_aggregate)
    if (is_optional_type(lhs) && !is_optional_type(rhs)) {
        if (is_null_type(rhs)) return true;
        return types_are_equal(optional_inner_type(lhs), rhs);
    }

    // A newtype is only equal to itself. An untyped number is one, e.g 'distance: Meters = 5;', and null is a pointer one
    if (lhs->newtype != rhs->newtype) {
        Type *newtype = lhs->newtype ? lhs : rhs;
        Type *other   = lhs->newtype ? rhs : lhs;
        if (other->newtype) return false;
        if (is_null_type(other) && newtype->kind == TYPE_POINTER) return true;
        if (is_primitive_type(other->kind) && is_primitive_type(newtype->kind)) {
            PrimitiveKind kind = ((TypePrimitive *)other)->kind;
            if (kind == PRIMITIVE_UNTYPED_INT || kind == PRIMITIVE_UNTYPED_FLOAT) return can_cast_implicitly(other, newtype);
        }
        return false;
    }

    if (is_primitive_type(lhs->kind) && is_primitive_type(rhs->kind)) {
        // @Incomplete - I think we only want constants that are untyped integers to implicitly convert
        // and not any integer type. E.g passing a variable declared as an int to a function accepting a float should fail
        //
        // Allow int to float implicit casting
        TypePrimitive *lhs_primitive = (TypePrimitive *) lhs;
        TypePrimitive *rhs_primitive = (TypePrimitive *) rhs;

        if (lhs_primitive->kind == rhs_primitive->kind) return true;

        return can_cast_implicitly(rhs, lhs);
    }

    if (lhs->kind == TYPE_STRING && rhs->kind == TYPE_STRING) {
        return true;
    }

    if ((lhs->kind == TYPE_STRUCT && rhs->kind == TYPE_STRUCT) || (lhs->kind == TYPE_ENUM && rhs->kind == TYPE_ENUM)) {
        return lhs == rhs || strcmp(type_identity(lhs), type_identity(rhs)) == 0;
    }

    if (lhs->kind == TYPE_ARRAY && rhs->kind == TYPE_ARRAY) {
        TypeArray *lhs_array = (TypeArray *)lhs;
        TypeArray *rhs_array = (TypeArray *)rhs;

        // Allow dynamic array to "fixed" array cast but not the other way around
        if (!(lhs_array->array_kind == ARRAY_DYNAMIC) && rhs_array->array_kind == ARRAY_DYNAMIC) return false;

        return types_are_equal(lhs_array->elem_type, rhs_array->elem_type);
    } 

    if (lhs->kind == TYPE_POINTER && rhs->kind == TYPE_POINTER) {
        Type *left_pointer_to  = ((TypePointer *)(lhs))->pointer_to;
        Type *right_pointer_to = ((TypePointer *)(rhs))->pointer_to;

        // Allow casting to/from void pointer
        if (right_pointer_to->kind == TYPE_VOID || left_pointer_to->kind == TYPE_VOID) {
            return true;
        }
        // A *Outer is a *Inner where Outer embeds Inner (@embed), like a pointer to its embedded member
        if (left_pointer_to->kind == TYPE_STRUCT && right_pointer_to->kind == TYPE_STRUCT &&
            embedded_offset((TypeStruct *)right_pointer_to, (TypeStruct *)left_pointer_to, 0) >= 0) {
            return true;
        }
        return types_are_equal(left_pointer_to, right_pointer_to);
    }

    // Allow spreaded slices or varargs to be passed as variadic parameters
    if (lhs->kind == TYPE_VARIADIC && rhs->kind == TYPE_VARIADIC) {
        // Match on the inner type
        Type *inner_lhs = ((TypeVariadic *) lhs)->type;
        Type *inner_rhs = ((TypeVariadic *) rhs)->type;

        return types_are_equal(inner_lhs, inner_rhs);
    }

    // Allow normal varargs passing
    if (lhs->kind == TYPE_VARIADIC && rhs->kind != TYPE_VARIADIC) {
        // Match on the inner type
        Type *inner_lhs = ((TypeVariadic *) lhs)->type;

        return types_are_equal(inner_lhs, rhs);
    }

    if (lhs->kind == TYPE_FUNCTION && rhs->kind == TYPE_FUNCTION) {
        TypeFunction *left_func = (TypeFunction *) lhs;
        TypeFunction *right_func = (TypeFunction *) rhs;

        if (left_func->node->parameters.count != right_func->node->parameters.count) {
            return false;
        }
        if (left_func->node->return_types.count != right_func->node->return_types.count) {
            return false;
        }

        // Compare parameter types
        for (int i = 0; i < left_func->node->parameters.count; i++) {
            AstIdentifier *left_param = ((AstIdentifier **)left_func->node->parameters.items)[i];
            AstIdentifier *right_param = ((AstIdentifier **)right_func->node->parameters.items)[i];

            bool match = types_are_equal(left_param->type, right_param->type);
            if (!match) return false;
        }

        // Compare return types
        for (int i = 0; i < left_func->node->return_types.count; i++) {
            Type *left_return_type = ((Type **)left_func->node->return_types.items)[i];
            Type *right_return_type = ((Type **)right_func->node->return_types.items)[i];

            bool match = types_are_equal(left_return_type, right_return_type);
            if (!match) return false;
        }

        return true;
    }

    if (lhs->kind == TYPE_ANY && rhs->kind == TYPE_ANY) {
        // Allow all types to cast into type any
        return true;
    }

    return false;
}

bool check_assignment(Typer *typer, AstAssignment *assign) {
    typer->checking_place = true;
    // Only 'x = value' gives x a value without using it. 'x.member = value' and 'x[i] = value' use x, e.g a pointer
    typer->plain_assignment_target = assign->op == ASSIGN_EQUAL && is_literal_identifier(assign->lhs);
    Type *lhs_type  = check_expression(typer, assign->lhs, NULL);
    typer->plain_assignment_target = false;
    if (!lhs_type) return false;

    if (!check_not_capture(typer, assign->lhs)) return false;

    if (assign->lhs->replacement && assign->lhs->replacement->head.kind == AST_OPTIONAL_CHAIN) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)assign->lhs, "Can't assign through ?., as there may be nothing to assign to");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Check that it has a value first, e.g with hasValue()");
        return false;
    }

    AstFunctionDefn *readonly = readonly_self_place(typer, assign->lhs);
    if (!readonly) readonly = readonly_self_method(typer, assign->lhs);
    if (readonly) {
        report_readonly_self(typer, (Ast *)assign->lhs, readonly, "assign to", assign->lhs);
        return false;
    }

    Type *expr_type = check_expression(typer, assign->expr, lhs_type);
    if (!expr_type) return false;

    // x = value ends a narrowing of x by its kind, after the value, which may still use it, e.g x = x.constant
    if (assign->op == ASSIGN_EQUAL && is_literal_identifier(assign->lhs) && typer->narrowings.count > 0) {
        AstIdentifier *target = ((AstLiteral *)assign->lhs)->as.value.identifier.resolved_identifier;
        if (target && narrowed_type(typer, target) && !end_narrowings(typer, target, (Ast *)assign)) return false;
    }

    if (!types_are_equal(lhs_type, expr_type)) {
        AstExpr *slice = collection_as_slice(typer, assign->expr, lhs_type);
        if (slice) {
            assign->expr = slice;
            expr_type    = slice->type;
        }
    }

    readonly = readonly_self_method(typer, assign->expr);
    if (readonly && expr_type->kind == TYPE_POINTER) {
        report_readonly_self(typer, (Ast *)assign->expr, readonly, "store the pointer", assign->expr);
        report_error_ast(typer->parser, LABEL_NOTE, NULL, "It could be used to change self. Copy it with *self instead");
        return false;
    }


    bool lhs_is_constant = false;
    AstExpr *place = assign->lhs;
    if (place->head.kind == AST_MEMBER_ACCESS && place->replacement) place = place->replacement; // e.g counting.total is the global 'total' of the namespace
    if (place->head.kind == AST_MEMBER_ACCESS) {
        AstIdentifier * member = ((AstMemberAccess *)(place))->struct_member;
        lhs_is_constant = member && (member->flags & IDENTIFIER_IS_CONSTANT);
    } 
    else if (place->head.kind == AST_ARRAY_ACCESS) {
        // @Incomplete: I guess this could be a constant?
        lhs_is_constant = false;
    }
    else if (is_literal_identifier(place)) {
        AstIdentifier *ident = ((AstLiteral *)(place))->as.value.identifier.resolved_identifier;
        assert(ident); // Is checked in check_expression so no need to check it here also
        lhs_is_constant = ident->flags & IDENTIFIER_IS_CONSTANT;
    } 
    else if (assign->lhs->head.kind == AST_UNARY && ((AstUnary *)assign->lhs)->operator == OP_POINTER_DEREFERENCE) {
        // @Incomplete: I guess this could be a constant?
        lhs_is_constant = false;
    }
    else {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)assign->lhs, "Invalid left hand side of assigment");
        return false;
    }

    if (lhs_is_constant) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(assign), "Cannot assign new value to constant");
        return false;
    }

    // a += b with an operator + of the program, e.g of a Vector2
    if (assign->op != ASSIGN_EQUAL) {
        bool handled = false;
        bool ok = check_operator_assignment(typer, assign, lhs_type, expr_type, &handled);
        if (handled) return ok;
        int token = compound_assignment_operator(assign->op);
        Type *types[2] = {lhs_type, expr_type};
        if (token && ((lhs_type->kind == TYPE_STRUCT && may_have_operators(lhs_type)) || (expr_type->kind == TYPE_STRUCT && may_have_operators(expr_type)))) {
            report_missing_operator(typer, (Ast *)assign, token, types, 2);
            return false;
        }
    }

    // options |= .verbose, options &= ~.verbose and options ^= .verbose of an enum flags
    bool is_flags_assign = (assign->op == ASSIGN_OR_EQUAL || assign->op == ASSIGN_AND_EQUAL || assign->op == ASSIGN_XOR_EQUAL) &&
                           lhs_type->kind == TYPE_ENUM && ((TypeEnum *)lhs_type)->node->is_flags;
    if (is_flags_assign && !types_are_equal(lhs_type, expr_type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(assign), "Operator '%s' takes a value of %s here, not %s", token_type_to_str((TokenType) assign->op), text_bold(type_to_str(lhs_type)), text_bold(type_to_str(expr_type)));
        return false;
    }
    if (assign->op != '=' && !is_flags_assign) {
        bool is_integer_only = assign->op != ASSIGN_PLUS_EQUAL && assign->op != ASSIGN_MINUS_EQUAL && assign->op != ASSIGN_TIMES_EQUAL && assign->op != ASSIGN_DIVIDE_EQUAL;
        if (is_integer_only && (lhs_type->kind != TYPE_INTEGER || expr_type->kind != TYPE_INTEGER)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(assign), "Operator '%s' is only allowed for integer types. Given type was '%s'", token_type_to_str((TokenType) assign->op), type_to_str(lhs_type->kind != TYPE_INTEGER ? lhs_type : expr_type));
            return false;
        }
        if (expr_type->kind != TYPE_INTEGER && expr_type->kind != TYPE_FLOAT) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(assign), "Compound operators are only allowed for int and float types. Given type was '%s'\n", type_to_str(expr_type));
            return false;
        }
    }

    if (assign->lhs->type->kind == TYPE_ANY && assign->expr->type->kind != TYPE_ANY) {
        // Insert an any cast
        AstCast *any_cast = generate_cast_to_any(typer, assign->expr);
        if (!any_cast) return false;
        assign->expr = (AstExpr *) any_cast;
        expr_type = any_cast->head.type;
    }

    // An untyped number, e.g a constant, becomes the number type of the place. It is checked to fit below
    bool untyped_fits = is_untyped_type(expr_type) && expr_type->kind == TYPE_INTEGER && (lhs_type->kind == TYPE_INTEGER || lhs_type->kind == TYPE_FLOAT);

    if (!untyped_fits && !value_fits(lhs_type, expr_type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(assign->expr), "Assignment type mismatch. Wanted type %s. Got type %s", type_to_str(lhs_type), type_to_str(expr_type));
        explain_interface_mismatch(typer, lhs_type, expr_type, assign->expr);
        hint_optional_unwrap(typer, lhs_type, expr_type);
        hint_error_embed(typer, lhs_type, expr_type);
        return false;
    }


    bool ok = leads_to_integer_overflow(typer, lhs_type, assign->expr);
    if (!ok) return false;

    if (assign->expr->head.kind == AST_ARRAY_LITERAL) {
        TypeArray *lhs_array = (TypeArray *) lhs_type;

        if (lhs_array->array_kind == ARRAY_FIXED) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(assign), "Cannot reassign a fixed size array. Only slices and dynamic arrays may be reassigned");
            // report_error_ast(typer->parser, LABEL_HINT, NULL, "If you really need to reassign the array, make a slice out of the fixed size array");
            return false;
        }
    }

    return true;
}

int get_alignment_of_type(Type *type) {
    if (type->kind == TYPE_STRUCT) {
        return ((TypeStruct *)(type))->alignment;
    }
    else if (type->kind == TYPE_STRING) {
        return 8;
    }
    else if (type->kind == TYPE_ANY) {
        return 8;
    }
    else if (type->kind == TYPE_ARRAY) {
        TypeArray *array_type = (TypeArray *) type;

        if (array_type->array_kind == ARRAY_FIXED) {
            return get_alignment_of_type(array_type->elem_type);
        } 
        else if (array_type->array_kind == ARRAY_SLICE || array_type->array_kind == ARRAY_DYNAMIC) {
            return 8;
        } 
        else {
            XXX;
        }
    }
    else {
        return type->size;
    }
}

bool check_struct_members(Typer *typer, AstStruct *ast_struct);

// Checks the constants declared inside a struct e.g 'Red :: Color{255, 0, 0, 255};' or 'make :: (capacity := 2) -> List<T>'
bool check_struct_constants(Typer *typer, AstStruct *ast_struct) {
    typer->current_scope = ast_struct->static_members;
    DynamicArray static_members = ast_struct->static_members->identifiers;
    for (int i = 0; i < static_members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)static_members.items)[i];

        if (member->flags & IDENTIFIER_IS_NAME_OF_STRUCT) {
            continue;
        }

        bool ok = check_declaration(typer, member->decl);
        if (!ok) return false;
    }
    typer->current_scope = ast_struct->static_members->parent;
    return true;
}

// Checks a constant of an instance of a generic struct where it is first used e.g List<int>.make(16), so that a constant
// that doesn't work for some type arguments e.g 'Limit :: 10 as T' only fails where it is used with them. It is checked
// where the generic struct is declared, outside of the function that uses it
static bool is_letter_of_name(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// The type parameter of a generic struct, e.g T, that the text of the declaration mentions as a word, or NULL. By the
// text, as the declaration of a generic struct isn't checked
static char *declaration_uses_type_param(AstDeclaration *decl, DynamicArray type_params) {
    AstFile *file = decl->head.file;
    if (file == NULL || file->text == NULL) return NULL;
    const char *text = file->text;
    int start = decl->head.start.input_idx, end = decl->head.end.input_idx;
    for (int i = 0; i < type_params.count; i++) {
        char  *name   = ((AstIdentifier **)type_params.items)[i]->name;
        size_t length = strlen(name);
        for (int at = start; at + (int) length <= end; at++) {
            if (strncmp(&text[at], name, length) != 0) continue;
            bool before = at > 0 && is_letter_of_name(text[at - 1]);
            bool after  = is_letter_of_name(text[at + length]);
            if (!before && !after) return name;
        }
    }
    return NULL;
}

// Checks a function of a generic struct that doesn't use its type parameters, in the scope of the generic struct, once
static bool check_generic_struct_function(Typer *typer, AstStruct *generic, AstIdentifier *constant, Ast *site) {
    AstDeclaration *decl = constant->decl;
    if (decl->head.flags & AST_FLAG_IS_TYPE_CHECKED) return true;
    if (decl->head.flags & AST_FLAG_HAS_ERRORS) return false;

    Typer saved_state = *typer;
    typer->current_file         = generic->head.file;
    typer->parser->current_file = generic->head.file;
    typer->current_scope        = generic->static_members;
    typer->enclosing_function   = NULL;

    bool ok = check_declaration(typer, decl);

    DynamicArray stack = typer->enclosing_function_stack;
    typer_restore_state(typer, saved_state);
    typer->enclosing_function_stack = stack;
    typer->inside_declaration       = saved_state.inside_declaration;

    if (!ok) {
        decl->head.flags |= AST_FLAG_HAS_ERRORS;
        if (site) report_error_ast(typer->parser, LABEL_NOTE, site, "... while checking '%s' of '%s' for this use", constant->name, generic->identifier->name);
    }
    return ok;
}

static bool check_instance_constant(Typer *typer, AstStruct *instance, AstIdentifier *constant, Ast *site) {
    AstDeclaration *decl = constant->decl;
    if (!decl || (decl->head.flags & AST_FLAG_IS_TYPE_CHECKED)) return true;
    if (decl->head.flags & AST_FLAG_HAS_ERRORS) return false; // Reported where it was first used

    Typer saved_state = *typer;
    typer->current_file         = instance->generic_struct->head.file;
    typer->parser->current_file = instance->generic_struct->head.file;
    typer->current_scope        = instance->static_members;
    typer->enclosing_function   = NULL;

    bool ok = check_declaration(typer, decl);

    DynamicArray stack = typer->enclosing_function_stack; // Might have been reallocated while checking
    typer_restore_state(typer, saved_state);
    typer->enclosing_function_stack = stack;
    typer->inside_declaration       = saved_state.inside_declaration;

    if (!ok) {
        decl->head.flags |= AST_FLAG_HAS_ERRORS;
        if (site) report_error_ast(typer->parser, LABEL_NOTE, site, "... while checking '%s' of '%s' for this use", constant->name, instance->identifier->name);
    }
    return ok;
}

bool check_struct_defn(Typer *typer, AstStruct *ast_struct) {
    int waiting = typer->struct_wait_list.count;
    typer->struct_check_depth += 1;
    bool ok = check_struct_members(typer, ast_struct);
    typer->struct_check_depth -= 1;
    if (!ok) {
        // Reported once. The structs that wait for it to be sized fail too, without another error
        ast_struct->head.flags |= AST_FLAG_HAS_ERRORS;
        typer->struct_wait_list.count = waiting;
    }
    return ok;
}

// Works out the size of a fixed array, also of the arrays in it, from the size of its elements
static void resize_fixed_array(Type *type) {
    if (type->kind != TYPE_ARRAY || ((TypeArray *)type)->array_kind != ARRAY_FIXED) return;
    TypeArray *array = (TypeArray *) type;
    resize_fixed_array(array->elem_type);
    array->head.size = array->capacity * array->elem_type->size;
}

bool check_struct_members(Typer *typer, AstStruct *ast_struct) {
    if (ast_struct->head.flags & AST_FLAG_IS_TYPE_CHECKED) {
        return true;
    }
    if (ast_struct->head.flags & AST_FLAG_HAS_ERRORS) {
        return false;
    }

    if (ast_struct->type_params.count > 0) {
        // Generic structs are not checked themselves, only their instances are. See instantiate_generic_struct()
        ast_struct->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
        return true;
    }

    TypeStruct *struct_type = (TypeStruct *) ast_struct->identifier->type;
    assert(struct_type != NULL && struct_type->head.kind == TYPE_STRUCT);

    typer->current_scope = ast_struct->members;
    DynamicArray members = ast_struct->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];

        // The default values of the members are not inside a function, even if the struct is checked while checking one
        AstFunctionDefn *enclosing_function = typer->enclosing_function;
        bool             checking_default   = typer->checking_member_default;
        typer->enclosing_function      = NULL;
        typer->checking_member_default = true;
        bool ok = check_declaration(typer, member->decl);
        typer->enclosing_function      = enclosing_function;
        typer->checking_member_default = checking_default;
        if (!ok) return false;

        if (member->flags & IDENTIFIER_IS_EMBEDDED) {
            Type *embedded = member->type->kind == TYPE_POINTER ? ((TypePointer *)member->type)->pointer_to : member->type;
            bool is_struct = embedded->kind == TYPE_STRUCT && !((TypeStruct *)embedded)->node->is_union;
            if (!is_struct || ast_struct->is_union) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *) member->decl, ast_struct->is_union ? "The variants of a union can't be embedded" : "Only a struct, or a pointer to one, can be embedded. '%s' is a %s", member->name, type_to_str(member->type));
                report_error_ast(typer->parser, LABEL_HINT, NULL, "@embed makes the members and methods of a struct member usable on the struct it is in");
                return false;
            }
        }

        if (member->decl->type == (Type *) struct_type) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *) member->decl, "Illegal recursive definition of type '%s'", struct_type->node->identifier->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Did you mean to give it type *%s?", struct_type->node->identifier->name);
            return false;
        }

        // A fixed array is sized by its elements, e.g 'cars: [8]Car' needs Car to be sized, also when Car is declared
        // further down. Its size was taken from the elements when it was resolved, so it is worked out again after
        Type *sized_by = member->type;
        while (sized_by->kind == TYPE_ARRAY && ((TypeArray *)sized_by)->array_kind == ARRAY_FIXED) {
            sized_by = ((TypeArray *)sized_by)->elem_type;
        }

        // An enum declared further down has no size before it is checked, also as the elements of a fixed array e.g 'kinds: [3]Kind'
        if (sized_by->kind == TYPE_ENUM && ((TypeEnum *)sized_by)->node && !(((TypeEnum *)sized_by)->node->head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
            Typer current_state = *typer;
            Type *ok = check_enum_defn(typer, ((TypeEnum *)sized_by)->node);
            typer_restore_state(typer, current_state);
            if (!ok) return false;
        }
        if (sized_by->kind == TYPE_ENUM && sized_by != member->type) resize_fixed_array(member->type);
        if (sized_by == (Type *) struct_type && sized_by != member->type) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *) member->decl, "Illegal recursive definition of type '%s'. It holds an array of itself", struct_type->node->identifier->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Did you mean a list or a slice, e.g [..]%s?", struct_type->node->identifier->name);
            return false;
        }

        if (sized_by->kind == TYPE_STRUCT) {
            if ( !(sized_by->flags & TYPE_IS_FULLY_SIZED) && sized_by != (Type *) struct_type) {
                AstStruct *non_checked_struct = ((TypeStruct *)sized_by)->node;

                // Check for cyclic sizing dependency
                for (int i = 0; i < typer->struct_wait_list.count; i++) {
                    AstIdentifier *waiting_struct = ((AstIdentifier **)typer->struct_wait_list.items)[i];
                    
                    if (non_checked_struct->identifier == waiting_struct) {
                        // Detected a cycle!
                        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)member->type, "Cyclic struct dependency detected. Struct %s and %s are dependent on eachothers types to be sized", waiting_struct->name, ast_struct->identifier->name);
                        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)ast_struct, "");
                        report_error_ast(typer->parser, LABEL_HINT, NULL, "One of the structs needs to be taken by pointer");
                        return NULL;
                    }
                }

                // Add ourself to the struct "needing to be sized" waiting list
                da_append(&typer->struct_wait_list, ast_struct->identifier);

                // Go typecheck the unknown struct
                Typer current_state = *typer;
                bool ok = check_struct_defn(typer, non_checked_struct);
                if (!ok) return NULL;
                typer_restore_state(typer, current_state);

                // Pop ourselves from the waiting list
                da_remove(&typer->struct_wait_list, typer->struct_wait_list.count - 1);
            }
            if (sized_by != member->type) resize_fixed_array(member->type);
        }

    }
    typer->current_scope = ast_struct->members->parent;

    
    // C-style struct alignment + padding
    int largest_alignment = 0;
    int offset  = 0;

    if (ast_struct->is_union) {
        // The tag, and then the variants on top of each other
        int payload_alignment = 1;
        int payload_size      = 0;
        for (int i = 1; i < members.count; i++) {
            AstIdentifier *member = ((AstIdentifier **)members.items)[i];
            if (member->decl && member->decl->values.count > 0) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)((AstExpr **)member->decl->values.items)[0], "The variants of a union can't have default values");
                return false;
            }
            int alignment = get_alignment_of_type(member->type);
            if (alignment > payload_alignment) payload_alignment = alignment;
            if (member->type->size > payload_size) payload_size = member->type->size;
        }

        int payload_offset = align_up(4, payload_alignment);
        ((AstIdentifier **)members.items)[0]->member_offset = 0;
        for (int i = 1; i < members.count; i++) {
            ((AstIdentifier **)members.items)[i]->member_offset = payload_offset;
        }
        offset            = payload_offset + payload_size;
        largest_alignment = payload_alignment > 4 ? payload_alignment : 4;
    }

    for (int i = 0; i < members.count && !ast_struct->is_union; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];

        int alignment = get_alignment_of_type(member->type);

        offset = align_up(offset, alignment);

        member->member_offset = offset;
        offset               += member->type->size;

        if (alignment > largest_alignment) {
            largest_alignment = alignment;
        }
    }

    ast_struct->head.flags |= AST_FLAG_IS_TYPE_CHECKED;

    struct_type->head.size  = align_up(offset, largest_alignment);
    struct_type->head.flags |= TYPE_IS_FULLY_SIZED;
    struct_type->alignment  = largest_alignment;


    // Check all constant members
    // NOTE: We first check the constant members after the struct has been sized, as
    // the constants might have expressions of the struct type itself. See constants_in_structs.sd
    // The constants of an instance of a generic struct are checked where they are first used. See check_instance_constant()
    if (!ast_struct->generic_struct && !check_struct_constants(typer, ast_struct)) return false;

    // The attributes of the struct, e.g @os.CliOptions(about: "..."), and of its members, e.g @json.Field(name: "id")
    for (int j = 0; j < ast_struct->identifier->attributes.count; j++) {
        if (!check_attribute_value(typer, ((AstStructLiteral **)ast_struct->identifier->attributes.items)[j])) return false;
    }
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        for (int j = 0; j < member->attributes.count; j++) {
            AstStructLiteral *value = ((AstStructLiteral **)member->attributes.items)[j];
            if (!check_attribute_value(typer, value)) return false;
        }
    }

    return true;
}

// True if the expression is known when compiling, so that it can be stored in the value of an attribute
bool is_constant_value(AstExpr *expr) {
    switch (expr->head.kind) {
    case AST_DEFAULT_VALUE: return true;   // Known from its type, e.g the first value of an enum without 0
    case AST_LITERAL: {
        AstLiteral *lit = (AstLiteral *)expr;
        if (lit->kind != LITERAL_IDENTIFIER) return true;
        AstIdentifier *ident = lit->as.value.identifier.resolved_identifier;
        return ident && (ident->flags & IDENTIFIER_IS_CONSTANT) && ident->value && is_constant_value(ident->value);
    }
    case AST_ENUM_LITERAL:
        return true;
    case AST_MEMBER_ACCESS: {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        if (ma->access_kind == MEMBER_ACCESS_ENUM_MEMBER) return true;
        if (ma->access_kind == MEMBER_ACCESS_STATIC_STRUCT_MEMBER) return ma->struct_member->value && is_constant_value(ma->struct_member->value);
        return false;
    }
    case AST_UNARY: {
        AstUnary *unary = (AstUnary *)expr;
        return unary->operator == OP_UNARY_MINUS && unary->expr->head.kind == AST_LITERAL && is_constant_value(unary->expr);
    }
    case AST_CAST:
        return is_constant_value(((AstCast *)expr)->expr);
    case AST_STRUCT_LITERAL: {
        AstStructLiteral *lit = (AstStructLiteral *)expr;
        for (int i = 0; i < lit->initializers.count; i++) {
            AstStructInitializer *init = ((AstStructInitializer **)lit->initializers.items)[i];
            if (!is_constant_value(init->value)) return false;
        }
        return true;
    }
    case AST_ARRAY_LITERAL: {
        // A fixed array, or a slice whose elements are static data. Not a dynamic array or a collection, which are made
        // with malloc when the program runs
        AstArrayLiteral *lit = (AstArrayLiteral *)expr;
        Type *type = expr->type;
        if (!type || type->kind != TYPE_ARRAY) return false;
        ArrayKind kind = ((TypeArray *)type)->array_kind;
        if (kind != ARRAY_FIXED && kind != ARRAY_SLICE) return false;
        for (int i = 0; i < lit->expressions.count; i++) {
            if (!is_constant_value(((AstExpr **)lit->expressions.items)[i])) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

// The value of an attribute on a struct member e.g @json.Field(name: "id") is a struct literal of a struct marked with @attribute,
// with values that are known when compiling, as it is stored in the program for reflection
bool check_attribute_value(Typer *typer, AstStructLiteral *value) {
    // A name that isn't declared, e.g @privte, is a misspelled attribute
    Type *written = value->explicit_type;
    if (written && written->kind == TYPE_NAME && !strchr(written->name, '.') && !lookup_from_scope(typer->parser, typer->current_scope, written->name)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "Unknown attribute '@%s'", written->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "The attributes of the language are @private, @deprecated(\"message\"), @attribute, @embed and @threadLocal. Others are structs marked with @attribute");
        return false;
    }

    Type *type = check_expression(typer, (AstExpr *)value, NULL);
    if (!type) return false;

    if (type->kind != TYPE_STRUCT || !((TypeStruct *)type)->node->is_attribute) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "'%s' is not an attribute", type_to_str(type));
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Mark the struct with @attribute to use its values as attributes");
        return false;
    }

    for (int i = 0; i < value->initializers.count; i++) {
        AstStructInitializer *init = ((AstStructInitializer **)value->initializers.items)[i];
        // A function in an attribute of the compiler, e.g the check of compiler.CheckCalls, which runs while compiling
        if (is_compile_time_attribute(typer, type) && init->value->type && init->value->type->kind == TYPE_FUNCTION) {
            AstFunctionDefn *function = ((TypeFunction *)init->value->type)->node;
            if (function && !function->is_lambda && !is_generic_function(function)) continue;
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)init->value, "A function in an attribute is a function declared with ::, e.g compiler.checkFormat");
            return false;
        }
        if (!is_constant_value(init->value)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)init->value, "The arguments of an attribute must be known when compiling");
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Use literals, enum values and constants");
            return false;
        }
    }

    // Members without an argument get their default value, which must also be known when compiling
    DynamicArray members = ((TypeStruct *)type)->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        AstExpr *fallback = member->decl && member->decl->values.count > 0 ? ((AstExpr **)member->decl->values.items)[0] : NULL;
        if (fallback && !is_constant_value(fallback)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)fallback, "The default values of an attribute struct must be known when compiling");
            return false;
        }
    }
    return true;
}

void push_enclosing_loop(Typer *typer, TokenType loop_type, AstFor *for_loop, AstWhile *while_loop) {
    EnclosingLoop *loop = ast_allocate(typer->parser, sizeof(EnclosingLoop));
    loop->parent = typer->enclosing_loop;
    loop->type = loop_type;
    if (loop_type == TOKEN_FOR) {
        loop->for_loop = for_loop;
    } else {
        loop->while_loop = while_loop;
    }

    typer->enclosing_loop = loop;
}

// Back to the loop around it, or to none after the outermost loop, so that 'break' after a loop isn't taken as inside it
EnclosingLoop *pop_enclosing_loop(Typer *typer) {
    if (typer->enclosing_loop) typer->enclosing_loop = typer->enclosing_loop->parent;
    return typer->enclosing_loop;
}

AstExpr *generate_member_of_identifier(Typer *typer, char *ident_name, char *member_name, Ast *at) {
    Parser *parser = typer->parser;

    AstLiteral *ident = ast_allocate(parser, sizeof(AstLiteral));
    ident->head.head       = *at;
    ident->head.head.kind  = AST_LITERAL;
    ident->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    ident->kind            = LITERAL_IDENTIFIER;
    ident->as.value.identifier.name   = ident_name;
    ident->as.value.identifier.length = (int)strlen(ident_name);

    AstLiteral *member = ast_allocate(parser, sizeof(AstLiteral));
    member->head.head       = *at;
    member->head.head.kind  = AST_LITERAL;
    member->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    member->kind            = LITERAL_IDENTIFIER;
    member->as.value.identifier.name   = member_name;
    member->as.value.identifier.length = (int)strlen(member_name);

    AstMemberAccess *ma = ast_allocate(parser, sizeof(AstMemberAccess));
    ma->head.head       = *at;
    ma->head.head.kind  = AST_MEMBER_ACCESS;
    ma->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    ma->left            = (AstExpr *)ident;
    ma->right           = (AstExpr *)member;
    return (AstExpr *)ma;
}

// Turns 'for key, value in m {...}' into 'for *entry in m.elements() { key := entry.key; value := entry.value; ... }'
bool desugar_key_value_for(Typer *typer, AstFor *ast_for) {
    Parser *parser = typer->parser;

    if (ast_for->is_by_pointer) {
        report_error_token(parser, LABEL_ERROR, ast_for->asterix, "Cannot loop by pointer over the keys and values of a map");
        report_error_ast(parser, LABEL_HINT, NULL, "Loop over the entries to change the values e.g for *entry in m { entry.value += 1; }");
        return false;
    }

    AstIdentifier *key   = ast_for->iterator;
    AstIdentifier *value = ast_for->index;

    char *entry_name = malloc(32);
    snprintf(entry_name, 32, "$entry%d", typer->next_hidden_local_id++);

    AstIdentifier *entry = ast_allocate(parser, sizeof(AstIdentifier));
    entry->head.kind  = AST_IDENTIFIER;
    entry->head.file  = ast_for->head.file;
    entry->head.start = ast_for->head.start;
    entry->head.end   = ast_for->head.start;
    entry->name       = entry_name;
    entry->scope      = ast_for->body;
    da_append(&ast_for->body->identifiers, entry);

    AstIdentifier *names[2] = { key, value };
    char *members[2]        = { "key", "value" };
    for (int i = 0; i < 2; i++) {
        AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
        decl->head.kind  = AST_DECLARATION;
        decl->head.file  = names[i]->head.file;
        decl->head.start = names[i]->head.start;
        decl->head.end   = names[i]->head.end;
        decl->head.flags = AST_FLAG_COMPILER_GENERATED;
        decl->idents     = da_init(1, sizeof(AstIdentifier *));
        decl->values     = da_init(1, sizeof(AstExpr *));
        decl->flags      = DECLARATION_INFER | DECLARATION_IS_COMPILER_GENERATED;

        AstExpr *member = generate_member_of_identifier(typer, entry_name, members[i], (Ast *)names[i]);
        da_append(&decl->idents, names[i]);
        da_append(&decl->values, member);
        names[i]->decl = decl;

        da_insert(&ast_for->body->statements, decl, i);
    }

    ast_for->iterator      = entry;
    ast_for->index         = NULL;
    ast_for->is_by_pointer = true; // The entries are not copied
    ast_for->kind          = FOR_WITH_NAMED_ITERATOR;
    return true;
}

// for arg in call.args, of a call that is known while compiling, e.g of a Code parameter: the body is put in for each
// argument, with arg the known part, so insertcode arg puts in the argument
static bool check_unrolled_for(Typer *typer, AstFor *ast_for, bool *handled) {
    *handled = false;
    AstExpr *iterable = ast_for->iterable;
    if (!iterable || iterable->head.kind != AST_MEMBER_ACCESS || typer->parser->ast_file == NULL) return true;
    AstMemberAccess *ma = (AstMemberAccess *)iterable;
    if (!is_literal_identifier(ma->right) || strcmp(((AstLiteral *)ma->right)->as.value.identifier.name, "args") != 0) return true;
    AstIdentifier *from = NULL;
    AstExpr *part = known_code(typer, ma->left, &from);
    if (!part || strcmp(code_kind(part), "call") != 0) return true;
    *handled = true;
    Parser *parser = typer->parser;
    if (ast_for->kind != FOR_WITH_NAMED_ITERATOR || ast_for->is_by_pointer) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ast_for, "A loop over the arguments of a known call names each argument, e.g for arg in call.args { ... }, and has no index yet");
        return false;
    }
    Type *code = ast_type(typer, "Code", (Ast *)iterable);
    if (!code) return false;
    Type *code_pointer = pointer_to(typer, code);

    AstBlock *unrolled    = ast_allocate(parser, sizeof(AstBlock));
    unrolled->head        = ast_for->body->head;
    unrolled->head.kind   = AST_BLOCK;
    unrolled->kind        = BLOCK_IMPERATIVE;
    unrolled->parent      = typer->current_scope;
    unrolled->statements  = da_init(4, sizeof(Ast *));
    unrolled->identifiers = da_init(1, sizeof(AstIdentifier *));
    unrolled->enclosing_function = typer->current_scope->enclosing_function;

    AstFunctionCall *call = (AstFunctionCall *)code_unwrap(part);
    for (int i = 0; i < code_argument_count(call); i++) {
        AstIdentifier *arg = ast_allocate(parser, sizeof(AstIdentifier));
        memcpy(arg, ast_for->iterator, sizeof(AstIdentifier));
        arg->type       = code_pointer;
        arg->known_code = code_argument(call, i)->value;
        arg->known_from = from;
        arg->flags     |= IDENTIFIER_IS_CONSTANT;
        AstBlock *body = reparse_loop_body(parser, ast_for, unrolled, typer->enclosing_function, arg);
        if (!body) return false;
        arg->scope = body;
        da_append(&unrolled->statements, body);
    }
    ast_for->unrolled = unrolled;

    // It isn't a loop of the program: break and continue are of a loop around it, which isn't allowed
    EnclosingLoop *loop = typer->enclosing_loop;
    typer->enclosing_loop = NULL;
    typer->runtime_branch_depth--;
    bool ok = check_block(typer, unrolled);
    typer->runtime_branch_depth++;
    typer->enclosing_loop = loop;
    return ok;
}

bool check_for(Typer *typer, AstFor *ast_for) {
    bool unrolled = false;
    bool unrolled_ok = check_unrolled_for(typer, ast_for, &unrolled);
    if (unrolled) return unrolled_ok;
    push_enclosing_loop(typer, TOKEN_FOR, ast_for, NULL);

    // for {...}
    if (ast_for->kind == FOR_INFINITY_AND_BEYOND) {
        // No header to check!
    }
    // for 0..10 {...}
    else if (ast_for->iterable->head.kind == AST_RANGE_EXPR) {
        // @Incomplete - Need to set type of index if being used!
        AstRangeExpr *range = (AstRangeExpr *)(ast_for->iterable);
        
        Type* type_start = check_expression(typer, range->start, NULL);
        Type* type_end   = check_expression(typer, range->end, NULL);
        if (!type_start || !type_end) return NULL;

        if (type_start->kind != TYPE_INTEGER && type_start->kind != TYPE_ENUM) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(range->start), "Range expressions must have integer type as bounds. Got type %s", type_to_str(type_start));
            return NULL;
        }
        if (type_end->kind != TYPE_INTEGER && type_end->kind != TYPE_ENUM) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(range->end), "Range expressions must have integer type as bounds. Got type %s", type_to_str(type_end));
            return NULL;
        }

        ast_for->iterator->type = primitive_type(PRIMITIVE_I32);
        ast_for->iterator->flags |= IDENTIFIER_IS_RESOLVED;

        if (ast_for->index) {
            ast_for->index->type = primitive_type(PRIMITIVE_I32);
            ast_for->index->flags |= IDENTIFIER_IS_RESOLVED;
        }

        // Allocate space for the iterator, start, end and optionally for the index
        assert(typer->enclosing_function != NULL);
        reserve_local_storage(typer->enclosing_function, 24);
        if (ast_for->index) {
            reserve_local_storage(typer->enclosing_function, 8);
        }
    }
    // for  x in xs {...}
    // for *x in xs {...}
    else {
        Type *type = check_expression(typer, (AstExpr *)ast_for->iterable, NULL);
        if (!type) return NULL;

        // A collection is iterated through the slice its elements() method gives e.g for x in xs
        if (type->kind == TYPE_STRUCT || (type->kind == TYPE_POINTER && ((TypePointer *)type)->pointer_to->kind == TYPE_STRUCT)) {
            TypeStruct *collection = (TypeStruct *)(type->kind == TYPE_POINTER ? ((TypePointer *)type)->pointer_to : type);
            if (!is_iterable(typer, collection)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ast_for->iterable), "Cannot iterate through expression of type %s", type_to_str(type));
                if (find_method(collection, "elements")) {
                    report_error_ast(typer->parser, LABEL_HINT, NULL, "%s has elements() but doesn't implement Iterable<T>. Write @implements(Iterable<T>) before it", collection->head.name);
                } else {
                    report_error_ast(typer->parser, LABEL_HINT, NULL, "Make %s an Iterable<T>: write @implements(Iterable<T>) before it and give it 'elements :: () -> []T'", collection->head.name);
                }
                return NULL;
            }

            AstFunctionCall *call = generate_method_call(typer, ast_for->iterable, "elements", NULL, 0);
            type = check_expression(typer, (AstExpr *)call, NULL);
            if (!type) return NULL;
            ast_for->iterable = (AstExpr *)call;

            // A map-like collection gives a key and a value to 'for key, value in m' instead of an element and an index
            if (ast_for->index && find_method(collection, "set") && type->kind == TYPE_ARRAY) {
                Type *entry_type = ((TypeArray *)type)->elem_type;
                if (entry_type->kind == TYPE_STRUCT && get_struct_member(((TypeStruct *)entry_type)->node, "key") && get_struct_member(((TypeStruct *)entry_type)->node, "value")) {
                    bool ok = desugar_key_value_for(typer, ast_for);
                    if (!ok) return NULL;
                }
            }
        }

        if (type->kind != TYPE_ARRAY && type->kind != TYPE_VARIADIC && type->kind != TYPE_STRING) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ast_for->iterable), "Cannot iterate through expression of type %s", type_to_str(type));
            return NULL;
        }

        if (ast_for->is_by_pointer && type->kind == TYPE_ARRAY && ((TypeArray *)type)->array_kind == ARRAY_FIXED) {
            AstFunctionDefn *readonly = readonly_self_place(typer, ast_for->iterable);
            if (readonly) {
                report_readonly_self(typer, (Ast *)ast_for->iterable, readonly, "iterate by pointer over", ast_for->iterable);
                report_error_ast(typer->parser, LABEL_NOTE, NULL, "The elements are inside self, so the pointers could be used to change self. Iterate by value instead e.g for v in ...");
                return NULL;
            }
        }

        Type *iterator_type = NULL;
        if (type->kind == TYPE_ARRAY)    iterator_type = ((TypeArray *)type)->elem_type;
        if (type->kind == TYPE_VARIADIC) iterator_type = ((TypeVariadic *)type)->type;
        if (type->kind == TYPE_STRING)   iterator_type = primitive_type(PRIMITIVE_CHAR);

        if (ast_for->is_by_pointer) {
            // Wrap the iterator in a pointer type
            TypePointer *ptr = type_alloc(&typer->parser->type_table, sizeof(TypePointer));
            ptr->head.head.kind  = AST_TYPE;
            ptr->head.head.start = ast_for->asterix.start;
            ptr->head.head.end   = ast_for->asterix.end;
            ptr->head.kind       = TYPE_POINTER;
            ptr->head.size       = 8;
            ptr->pointer_to      = iterator_type;

            iterator_type = (Type *) ptr;
        }

        ast_for->iterator->type = iterator_type;
        ast_for->iterator->flags |= IDENTIFIER_IS_RESOLVED;

        if (ast_for->index) {
            ast_for->index->type = primitive_type(PRIMITIVE_I32);
            ast_for->index->flags |= IDENTIFIER_IS_RESOLVED;
        }

        // Allocate space for iterator, pointer to head of array, stop condition (count) and index
        assert(typer->enclosing_function != NULL);
        reserve_local_storage(typer->enclosing_function, ast_for->iterator->type->size + 24);
    }

    bool ok = check_block(typer, ast_for->body);
    if (!ok) return false;

    pop_enclosing_loop(typer);

    return true;
}

bool check_while(Typer *typer, AstWhile *ast_while) {
    push_enclosing_loop(typer, TOKEN_WHILE, NULL, ast_while);

    Type *cond_type = check_expression(typer, ast_while->condition, NULL);
    if (!cond_type) return false;

    if (!check_condition_type(typer, ast_while->condition, cond_type)) return false;

    bool ok = check_block(typer, ast_while->body);
    if (!ok) return false;

    pop_enclosing_loop(typer);

    return true;
}

AstEnumerator *enum_value_is_unique(AstEnum *ast_enum, int value) {
    for (int i = 0; i < ast_enum->enumerators.count; i++) {
        AstEnumerator *etor = ((AstEnumerator **)(ast_enum->enumerators.items))[i];
        if (!(etor->head.flags & AST_FLAG_IS_TYPE_CHECKED)) continue;

        if (etor->value == value) return etor;
    }
    
    return NULL;
}

// Where the text of an expression starts: some nodes start at their operator, e.g a call at its '(', so this is the
// start of the leftmost part of it, e.g the n of next() == 5
static int expression_text_start(AstExpr *expr) {
    int start = expr->head.start.input_idx;
    AstExpr *left = NULL;
    switch (expr->head.kind) {
    case AST_BINARY:        left = ((AstBinary *)expr)->left; break;
    case AST_FUNCTION_CALL: left = ((AstFunctionCall *)expr)->expression; break;
    case AST_MEMBER_ACCESS: left = ((AstMemberAccess *)expr)->left; break;
    case AST_ARRAY_ACCESS:  left = ((AstArrayAccess *)expr)->left; break;
    case AST_CAST:          left = ((AstCast *)expr)->is_as_cast ? ((AstCast *)expr)->expr : NULL; break;
    default: break;
    }
    if (left) {
        int inner = expression_text_start(left);
        if (inner < start) start = inner;
    }
    return start;
}

bool check_expr_stmt(Typer *typer, AstExprStmt *expr_stmt) {
    Type *expr_type = check_expression(typer, expr_stmt->expr, NULL);
    if (expr_type == NULL) {
        return false;
    }
    // f(); of a function that gives only an error: the error isn't taken, so it is thrown
    AstExpr *expr = expr_stmt->expr;
    if (expr->head.kind == AST_FUNCTION_CALL && !(expr->head.flags & AST_FLAG_THROWS_ON_ERROR) && is_error_type(typer, expr_type)) {
        ((AstFunctionCall *)expr)->results = expr_type;
        expr->head.flags |= AST_FLAG_THROWS_ON_ERROR;
    }
    return true;
}

// The variable of the function that a place is in, e.g x of x, x.pos, or x.cells[2] when cells is a fixed array: memory of
// the function, which is gone when it returns. Null when the place is reached through a pointer, a slice or a list, which
// point somewhere else, or is a global
static AstIdentifier *local_of_place(Typer *typer, AstExpr *place) {
    switch (place->head.kind) {
    case AST_LITERAL: {
        AstLiteral *literal = (AstLiteral *)place;
        if (literal->kind != LITERAL_IDENTIFIER) return NULL;
        AstIdentifier *ident = literal->as.value.identifier.resolved_identifier;
        if (!ident) ident = lookup_from_scope(typer->parser, typer->current_scope, literal->as.value.identifier.name);
        if (!ident || (ident->flags & (IDENTIFIER_IS_GLOBAL | IDENTIFIER_IS_CONSTANT))) return NULL;
        if (!ident->scope || !typer->enclosing_function || ident->scope->enclosing_function != typer->enclosing_function) return NULL;
        return ident;
    }
    case AST_MEMBER_ACCESS: {
        AstMemberAccess *ma = (AstMemberAccess *)place;
        if (ma->access_kind != MEMBER_ACCESS_STRUCT_MEMBER || !ma->left->type || ma->left->type->kind != TYPE_STRUCT) return NULL;
        return local_of_place(typer, ma->left);   // A member of a struct value, not through a pointer
    }
    case AST_ARRAY_ACCESS: {
        AstArrayAccess *aa = (AstArrayAccess *)place;
        Type *left = aa->left->type;
        if (!left || left->kind != TYPE_ARRAY || ((TypeArray *)left)->array_kind != ARRAY_FIXED) return NULL;
        return local_of_place(typer, aa->left);   // An element of a fixed array, which is in the variable
    }
    default:
        return NULL;
    }
}

// A value that is returned must not point into the variables of the function, which are gone when it returns: &x of a
// variable x, also inside a struct or an array literal, and a fixed array of the function given as a slice
// A literal whose address can be taken, e.g &Point{1, 2}. null and names aren't
static bool is_addressable_literal(AstExpr *expr) {
    if (expr->head.kind == AST_STRUCT_LITERAL || expr->head.kind == AST_ARRAY_LITERAL || expr->head.kind == AST_ENUM_LITERAL) return true;
    if (expr->head.kind != AST_LITERAL) return false;
    LiteralKind kind = ((AstLiteral *)expr)->kind;
    return kind != LITERAL_IDENTIFIER && kind != LITERAL_NULL;
}

static bool check_not_dangling(Typer *typer, AstExpr *value, Type *wanted) {
    if (value->head.kind == AST_UNARY && ((AstUnary *)value)->operator == OP_ADDRESS_OF && is_addressable_literal(((AstUnary *)value)->expr)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "This returns the address of a literal, which is a hidden variable of the function, gone when it returns");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Return the value itself, or make it with new, e.g p := new(%s)", value->type ? type_to_str(((TypePointer *)value->type)->pointer_to) : "T");
        return false;
    }
    if (value->head.kind == AST_UNARY && ((AstUnary *)value)->operator == OP_ADDRESS_OF) {
        AstIdentifier *local = local_of_place(typer, ((AstUnary *)value)->expr);
        if (!local) return true;
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "This returns the address of '%s', a variable of the function, which is gone when it returns", local->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Return the value itself, or make it with new, e.g p := new(%s)", local->type ? type_to_str(local->type) : "T");
        return false;
    }
    if (value->head.kind == AST_STRUCT_LITERAL) {
        AstStructLiteral *lit = (AstStructLiteral *)value;
        for (int i = 0; i < lit->initializers.count; i++) {
            AstStructInitializer *init = ((AstStructInitializer **)lit->initializers.items)[i];
            if (!check_not_dangling(typer, init->value, NULL)) return false;
        }
        return true;
    }
    if (value->head.kind == AST_ARRAY_LITERAL) {
        AstArrayLiteral *lit = (AstArrayLiteral *)value;
        for (int i = 0; i < lit->expressions.count; i++) {
            if (!check_not_dangling(typer, ((AstExpr **)lit->expressions.items)[i], NULL)) return false;
        }
        return true;
    }
    // A fixed array of the function where a slice is wanted: the slice would point into it
    if (wanted && wanted->kind == TYPE_ARRAY && ((TypeArray *)wanted)->array_kind == ARRAY_SLICE &&
        value->type && value->type->kind == TYPE_ARRAY && ((TypeArray *)value->type)->array_kind == ARRAY_FIXED) {
        AstIdentifier *local = local_of_place(typer, value);
        if (!local) return true;
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "This returns a slice of '%s', a fixed array of the function, which is gone when it returns", local->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Return a list, e.g [..]%s, or a struct with the array as a member", type_to_str(((TypeArray *)value->type)->elem_type));
        return false;
    }
    return true;
}

bool check_return(Typer *typer, AstReturn *ast_return) {
    AstFunctionDefn *ef = typer->enclosing_function;
    if (ef == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ast_return), "Attempting to return outside of a function");
        return false;
    }

    ast_return->enclosing_function = ef;

    // The expression of a short lambda e.g x => x * 2. Its type is the return type, unless the type is known from where it is used
    if (ef->is_short_lambda && ast_return->values.count == 1) {
        AstExpr *value  = ((AstExpr **)ast_return->values.items)[0];
        Type    *wanted = ((Type **)ef->return_types.items)[0];
        if (ef->infer_return_type) {
            Type *type = check_expression(typer, value, NULL);
            if (!type) return false;
            if (type->kind == TYPE_TUPLE) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "A lambda of one expression gives one value, but this gives %s", text_bold(type_to_str(type)));
                return false;
            }
            if (is_untyped_type(type)) type = solidify_untyped_expr(value, type); // Like x := 1
            ((Type **)ef->return_types.items)[0] = type;
            ef->infer_return_type = false;
            wanted = type;
        }

        // A lambda that gives nothing e.g x => print(x), is a call and not a return of a value
        if (wanted->kind == TYPE_VOID) {
            if (value->type == NULL && !check_expression(typer, value, NULL)) return false;
            AstExprStmt *stmt = ast_allocate(typer->parser, sizeof(AstExprStmt));
            stmt->head.head.kind  = AST_EXPR_STMT;
            stmt->head.head.file  = value->head.file;
            stmt->head.head.start = value->head.start;
            stmt->head.head.end   = value->head.end;
            stmt->expr = value;
            DynamicArray *statements = &ef->body->statements;
            for (int i = 0; i < statements->count; i++) {
                if (((Ast **)statements->items)[i] == (Ast *)ast_return) ((Ast **)statements->items)[i] = (Ast *)stmt;
            }
            return true; // e.g x => x * 2 for a (int) -> void leaves the value unused, like a statement does
        }
    }

    // Cross-match the types evaluated from the return values against the defined return types of the function
    for (int i = 0; i < ast_return->values.count; i++) {
        AstExpr *return_value = ((AstExpr **)ast_return->values.items)[i];
        Type    *wanted_type  = i < ef->return_types.count ? ((Type **)ef->return_types.items)[i] : NULL; // Too many values are reported below

        typer->wants_all_results = ast_return->values.count < ef->return_types.count; // return f() of the results of f
        Type *ok = check_expression(typer, return_value, wanted_type);
        if (!ok) return false;
        if (!check_not_dangling(typer, return_value, wanted_type)) return false;

        if (wanted_type && !types_are_equal(wanted_type, return_value->type)) {
            AstExpr *slice = collection_as_slice(typer, return_value, wanted_type);
            if (slice) {
                ((AstExpr **)ast_return->values.items)[i] = slice;
                return_value = slice;
            }
        }

        AstFunctionDefn *readonly = readonly_self_method(typer, return_value);
        if (readonly && return_value->type->kind == TYPE_POINTER) {
            report_readonly_self(typer, (Ast *)return_value, readonly, "return the pointer", return_value);
            report_error_ast(typer->parser, LABEL_NOTE, NULL, "It could be used to change self. Return a copy with *self instead");
            return false;
        }
    }

    TypeTuple *returning_tuple   = make_tuple_type_from_expression_list(typer, ast_return->values);
    TypeTuple *func_return_types = make_tuple_type_from_type_list(typer, ef->return_types);

    if (returning_tuple->types.count > func_return_types->types.count) {
        AstExpr *last_return_value = ((AstExpr **)ast_return->values.items)[ast_return->values.count - 1];
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(last_return_value), "Too many return values. Want type %s, got type %s", text_bold(type_to_str((Type *)func_return_types)), text_bold(type_to_str((Type *)returning_tuple)));
        return false;
    }

    if (returning_tuple->types.count < func_return_types->types.count) {
        AstExpr *last_return_value = ((AstExpr **)ast_return->values.items)[ast_return->values.count - 1];
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(last_return_value), "Not enough return values. Want type %s, got type %s", text_bold(type_to_str((Type *)func_return_types)), text_bold(type_to_str((Type *)returning_tuple)));
        return false;
    }

    for (int i = 0; i < returning_tuple->types.count; i++) {
        Type *given  = ((Type **)returning_tuple->types.items)[i];
        Type *wanted = ((Type **)ef->return_types.items)[i];

        // @Incomplete: Like arguments, return values may both widen (i32 to i64) and narrow (i64 to i32), as existing code depends on narrowing
        if (!types_fit_either_way(wanted, given)) {
            // Seek to find the corresponding return value that causes the type mismatch
            int      type_index = -1;
            AstExpr *failing_return_value = NULL;
            for (int j = 0; j < ast_return->values.count; j++) {
                AstExpr *return_value = ((AstExpr **)ast_return->values.items)[j];

                if (return_value->type->kind == TYPE_TUPLE) {
                    TypeTuple *tuple = (TypeTuple *) return_value->type;
                    type_index += tuple->types.count;
                } else {
                    type_index += 1;
                }

                if (type_index == i) {
                    failing_return_value = return_value;
                    break;
                }
            }

            if (failing_return_value == NULL) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(given), "Compiler Error: Failed to find the mismatching return value that is causing a type mismatch");
                return false;    
            }

            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(failing_return_value), "Return type mismatch. Wanted type %s, got type %s", text_bold(type_to_str((Type *)func_return_types)), text_bold(type_to_str((Type *)returning_tuple)));
            hint_narrowing(typer, wanted, given);
            if (wanted->kind != TYPE_VOID) {
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(func_return_types), "Here is the return types of function '%s'", ef->identifier->name);
            }
            
            return false;
        }
    }
    
    return true;
}

// A condition is a bool. A pointer (also an error) is compared with null, e.g 'if p != null', so it reads what it means
static bool check_condition_type(Typer *typer, AstExpr *expr, Type *type) {
    if (type->kind == TYPE_BOOL) return true;
    if (is_error_type(typer, type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "An error isn't a condition. Compare it with null, e.g 'err != null' when there is one, or 'err == null' when it worked");
    } else if (type->kind == TYPE_POINTER) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "A pointer isn't a condition. Compare it with null, e.g 'p != null' when it is set, or 'p == null' when it isn't");
    } else {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "A condition is a bool, but this is %s", text_bold(type_to_str(type)));
    }
    return false;
}

//
// switch
//
// A switch is turned into a hidden local holding the value it switches on and a chain of ifs (AstSwitch.lowered), which is what is
// checked and lowered. So a case value can be anything that can be compared with ==
//

AstBinary *make_binary(Typer *typer, TokenType op, AstExpr *left, AstExpr *right, Ast *at) {
    AstBinary *binary       = ast_allocate(typer->parser, sizeof(AstBinary));
    binary->head.head.kind  = AST_BINARY;
    binary->head.head.file  = at->file;
    binary->head.head.start = at->start;
    binary->head.head.end   = at->end;
    binary->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    binary->operator        = op;
    binary->left            = left;
    binary->right           = right;
    return binary;
}

// The condition of one value of a case
AstExpr *case_condition(Typer *typer, AstSwitch *sw, AstIdentifier *subject, AstExpr *value) {
    Ast *at = (Ast *)value;

    // case 1..10 or case 1...10
    if (value->head.kind == AST_RANGE_EXPR) {
        AstRangeExpr *range = (AstRangeExpr *)value;
        AstExpr *low  = (AstExpr *)make_binary(typer, TOKEN_GREATER_EQUAL, (AstExpr *)make_resolved_identifier_literal(typer, subject, at), range->start, at);
        AstExpr *high = (AstExpr *)make_binary(typer, range->inclusive ? TOKEN_LESS_EQUAL : '<', (AstExpr *)make_resolved_identifier_literal(typer, subject, at), range->end, at);
        return (AstExpr *)make_binary(typer, TOKEN_LOGICAL_AND, low, high, at);
    }

    (void)sw;
    return (AstExpr *)make_binary(typer, TOKEN_DOUBLE_EQUAL, (AstExpr *)make_resolved_identifier_literal(typer, subject, at), value, at);
}

// subject.member, for the members the compiler reads itself e.g the tag of a union
AstExpr *member_of_local(Typer *typer, AstIdentifier *local, char *member_name, Ast *at) {
    AstLiteral *member = ast_allocate(typer->parser, sizeof(AstLiteral));
    member->head.head       = *at;
    member->head.head.kind  = AST_LITERAL;
    member->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    member->kind            = LITERAL_IDENTIFIER;
    member->as.value.identifier.name   = member_name;
    member->as.value.identifier.length = (int)strlen(member_name);

    AstMemberAccess *ma = ast_allocate(typer->parser, sizeof(AstMemberAccess));
    ma->head.head       = *at;
    ma->head.head.kind  = AST_MEMBER_ACCESS;
    ma->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    ma->left            = (AstExpr *)make_resolved_identifier_literal(typer, local, at);
    ma->right           = (AstExpr *)member;
    return (AstExpr *)ma;
}

// The variant of a case of a switch on a union e.g .circle
AstIdentifier *case_variant(Typer *typer, TypeStruct *union_type, AstExpr *value) {
    if (value->head.kind != AST_ENUM_LITERAL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "A case of a switch on a union is a variant of the union e.g .%s", ((AstIdentifier **)union_type->node->members->identifiers.items)[1]->name);
        return NULL;
    }
    char *name = ((AstEnumLiteral *)value)->identifier->name;
    AstIdentifier *variant = union_variant(union_type, name);
    if (variant == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "'%s' is not a variant of %s", name, type_to_str((Type *)union_type));
        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)union_type->node, "Here is the definition of %s", type_to_str((Type *)union_type));
        return NULL;
    }
    index_identifier_use((Ast *)value, variant);
    return variant;
}

bool declare_switch_binding(Typer *typer, AstSwitch *sw, AstCase *c, AstExpr *value);

// Declares the name of 'switch v in shape' at the start of a case: the value of the variant, or a pointer to it when switching on a pointer
bool declare_case_binding(Typer *typer, AstSwitch *sw, AstCase *c, AstIdentifier *subject, AstIdentifier *variant, bool by_pointer) {
    Parser *parser = typer->parser;
    Ast    *at     = (Ast *)c;

    AstExpr *value = NULL;
    if (variant == NULL) {
        value = (AstExpr *)make_resolved_identifier_literal(typer, subject, at); // More than one variant: the union itself
    } else {
        value = member_of_local(typer, subject, variant->name, at);
        if (by_pointer) {
            AstUnary *address = ast_allocate(parser, sizeof(AstUnary));
            address->head.head       = value->head;
            address->head.head.kind  = AST_UNARY;
            address->head.head.flags = AST_FLAG_COMPILER_GENERATED;
            address->operator        = OP_ADDRESS_OF;
            address->expr            = value;
            value = (AstExpr *)address;
        }
    }

    return declare_switch_binding(typer, sw, c, value);
}

// Declares the name of 'switch v in x' at the start of a case, with the value
bool declare_switch_binding(Typer *typer, AstSwitch *sw, AstCase *c, AstExpr *value) {
    Parser *parser = typer->parser;
    AstIdentifier *binding = make_identifier_from_string(parser, sw->binding.as_value.value.identifier.name, NULL);
    binding->head.file  = sw->head.head.file;
    binding->head.start = sw->binding.start;
    binding->head.end   = sw->binding.end;
    binding->scope      = c->block;

    AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind  = AST_DECLARATION;
    decl->head.file  = sw->head.head.file;
    decl->head.start = c->head.start;
    decl->head.end   = c->head.start;
    decl->head.flags = AST_FLAG_COMPILER_GENERATED;
    decl->idents     = da_init(1, sizeof(AstIdentifier *));
    decl->values     = da_init(1, sizeof(AstExpr *));
    decl->flags      = DECLARATION_INFER | DECLARATION_IS_COMPILER_GENERATED;
    da_append(&decl->idents, binding);
    da_append(&decl->values, value);
    binding->decl = decl;

    if (find_identifier_in_scope(c->block, binding->name)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)find_identifier_in_scope(c->block, binding->name), "'%s' is already the name of the value of the switch", binding->name);
        return false;
    }
    da_append(&c->block->identifiers, binding);
    da_insert(&c->block->statements, decl, 0);
    return true;
}

// The value of a case value that is a constant enum value or integer, for finding values that are handled twice
bool case_constant(AstExpr *value, int64_t *out) {
    if (value->head.kind == AST_ENUM_LITERAL) {
        AstEnumLiteral *lit = (AstEnumLiteral *)value;
        if (lit->enum_member == NULL || lit->enum_member->is_group) return false;   // A group takes the values no other case has
        *out = lit->enum_member->value;
        return true;
    }
    if (value->head.kind == AST_MEMBER_ACCESS) {
        AstMemberAccess *ma = (AstMemberAccess *)value;
        if (ma->access_kind != MEMBER_ACCESS_ENUM_MEMBER || ma->enum_member == NULL || ma->enum_member->head.kind == AST_IDENTIFIER) return false;
        *out = ma->enum_member->value;
        return true;
    }
    if (value->head.kind == AST_LITERAL && ((AstLiteral *)value)->kind == LITERAL_INTEGER) {
        *out = ((AstLiteral *)value)->as.value.integer;
        return true;
    }
    if (value->head.kind == AST_UNARY && ((AstUnary *)value)->operator == OP_UNARY_MINUS && case_constant(((AstUnary *)value)->expr, out)) {
        *out = -*out;
        return true;
    }
    return false;
}

// switch v in shape { case .circle { ... } }: each case tests the tag, and declares v as the value of its variant
bool check_union_switch(Typer *typer, AstSwitch *sw, AstIdentifier *subject, TypeStruct *union_type, bool by_pointer, AstBlock *lowered, AstBlock *scope_before) {
    Parser *parser = typer->parser;
    DynamicArray variants = union_type->node->members->identifiers;
    bool *handled = calloc(variants.count, sizeof(bool));

    AstIf *first = NULL;
    for (int i = 0; i < sw->cases.count; i++) {
        AstCase *c = ((AstCase **)sw->cases.items)[i];
        if (c->is_else) {
            if (first) first->else_block = c->block;
            else       da_append(&lowered->statements, c->block);
            break;
        }

        AstExpr       *condition = NULL;
        AstIdentifier *only      = NULL;
        for (int j = 0; j < c->values.count; j++) {
            AstExpr *value = ((AstExpr **)c->values.items)[j];
            AstIdentifier *variant = case_variant(typer, union_type, value);
            if (!variant) { typer->current_scope = scope_before; return false; }

            if (handled[variant->member_index]) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)value, "The variant '%s' is handled by an earlier case of the switch", variant->name);
                typer->current_scope = scope_before;
                return false;
            }
            handled[variant->member_index] = true;
            only = variant;

            AstExpr *tag  = union_kind_value(typer, variant, (Ast *)value);
            AstExpr *test = (AstExpr *)make_binary(typer, TOKEN_DOUBLE_EQUAL, member_of_local(typer, subject, "$tag", (Ast *)value), tag, (Ast *)value);
            condition = condition ? (AstExpr *)make_binary(typer, TOKEN_LOGICAL_OR, condition, test, (Ast *)value) : test;
        }

        if (sw->binding.type != TOKEN_NONE) {
            AstIdentifier *variant = c->values.count == 1 ? only : NULL;
            if (!(variant && variant->type->kind == TYPE_VOID)) {
                if (!declare_case_binding(typer, sw, c, subject, variant, by_pointer)) { typer->current_scope = scope_before; return false; }
            }
        }

        AstIf *ast_if      = ast_allocate(parser, sizeof(AstIf));
        ast_if->head.kind  = AST_IF;
        ast_if->head.file  = c->head.file;
        ast_if->head.start = c->head.start;
        ast_if->head.end   = c->head.end;
        ast_if->head.flags = AST_FLAG_COMPILER_GENERATED;
        ast_if->condition  = condition;
        ast_if->then_block = c->block;
        ast_if->else_ifs   = da_init(1, sizeof(AstIf *));

        if (first == NULL) {
            first = ast_if;
            da_append(&lowered->statements, first);
        } else {
            da_append(&first->else_ifs, ast_if);
        }
    }

    bool ok = check_block(typer, lowered);
    typer->current_scope = scope_before;
    if (!ok) return false;

    bool has_else = sw->cases.count > 0 && ((AstCase **)sw->cases.items)[sw->cases.count - 1]->is_else;
    sw->is_exhaustive = true; // Every variant is handled, or there is an else. Otherwise it is an error below
    if (!has_else) {
        StringBuilder missing = sb_init(32);
        int missing_count = 0;
        for (int i = 1; i < variants.count; i++) {
            if (handled[i]) continue;
            if (missing_count > 0) sb_append(&missing, ", ");
            sb_append(&missing, ".%s", ((AstIdentifier **)variants.items)[i]->name);
            missing_count++;
        }
        if (missing_count > 0) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)sw->subject, "The switch doesn't handle %s of %s", sb_to_string(&missing), type_to_str((Type *)union_type));
            report_error_ast(parser, LABEL_HINT, NULL, "Add a case for %s, or an else", missing_count == 1 ? "it" : "them");
            return false;
        }
    }
    free(handled);
    return true;
}

// The type of a case of a switch on an interface, e.g the *Circle of 'case *Circle { ... }'
static Type *case_interface_type(Typer *typer, TypeStruct *interface, AstExpr *value) {
    bool is_pointer = value->head.kind == AST_UNARY && ((AstUnary *)value)->operator == OP_POINTER_DEREFERENCE;
    AstExpr *named = is_pointer ? ((AstUnary *)value)->expr : NULL;
    if (!named || named->head.kind != AST_LITERAL || ((AstLiteral *)named)->kind != LITERAL_IDENTIFIER) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "A case of a switch on an interface is a pointer type, e.g case *Circle { ... }");
        return NULL;
    }
    Type *name = type_alloc(&typer->parser->type_table, sizeof(Type));
    name->head  = value->head;
    name->head.kind = AST_TYPE;
    name->kind  = TYPE_NAME;
    name->name  = ((AstLiteral *)named)->as.value.identifier.name;
    Type *pointer = (Type *) generate_pointer_to_type(typer->parser, name);
    pointer->head = value->head;
    pointer->head.kind = AST_TYPE;
    Type *type = resolve_type(typer, pointer);
    if (!type) return NULL;
    char why[512];
    if (interface_mismatch(typer, interface, type, why, sizeof(why))) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "A %s is never a %s", interface->head.name, type_to_str(type));
        report_error_ast(typer->parser, LABEL_HINT, NULL, "%s", why);
        return NULL;
    }
    return type;
}

// An interface as a type, e.g of a case 'case *Circle': if its value is of that type, or with 'test' false, the value
static AstCast *make_interface_cast(Typer *typer, AstIdentifier *subject, Type *type, bool test, Ast *at) {
    AstCast *cast = ast_allocate(typer->parser, sizeof(AstCast));
    cast->head.head       = *at;
    cast->head.head.kind  = AST_CAST;
    cast->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    cast->expr            = (AstExpr *)make_resolved_identifier_literal(typer, subject, at);
    cast->cast_to         = type;
    cast->is_as_cast      = true;
    cast->is_type_test    = test;
    return cast;
}

// switch v in shape { case *Circle { ... } else { ... } }: each case tests the type of the value of the interface, and
// declares v as a pointer of that type. The types of an interface are open, so only an else makes it handle all
bool check_interface_switch(Typer *typer, AstSwitch *sw, AstIdentifier *subject, TypeStruct *interface, AstBlock *lowered, AstBlock *scope_before) {
    AstIf *first = NULL;
    for (int i = 0; i < sw->cases.count; i++) {
        AstCase *c = ((AstCase **)sw->cases.items)[i];
        if (c->is_else) {
            if (first) first->else_block = c->block;
            else       da_append(&lowered->statements, c->block);
            break;
        }

        AstExpr *condition = NULL;
        Type    *only      = NULL;
        for (int j = 0; j < c->values.count; j++) {
            AstExpr *value = ((AstExpr **)c->values.items)[j];
            Type *type = case_interface_type(typer, interface, value);
            if (!type) { typer->current_scope = scope_before; return false; }
            only = type;
            AstExpr *test = (AstExpr *)make_interface_cast(typer, subject, type, true, (Ast *)value);
            condition = condition ? (AstExpr *)make_binary(typer, TOKEN_LOGICAL_OR, condition, test, (Ast *)value) : test;
        }

        if (sw->binding.type != TOKEN_NONE) {
            // One type: a pointer of it. More: the interface itself
            AstExpr *value = c->values.count == 1 ? (AstExpr *)make_interface_cast(typer, subject, only, false, (Ast *)c)
                                                  : (AstExpr *)make_resolved_identifier_literal(typer, subject, (Ast *)c);
            if (!declare_switch_binding(typer, sw, c, value)) { typer->current_scope = scope_before; return false; }
        }

        AstIf *ast_if      = ast_allocate(typer->parser, sizeof(AstIf));
        ast_if->head.kind  = AST_IF;
        ast_if->head.file  = c->head.file;
        ast_if->head.start = c->head.start;
        ast_if->head.end   = c->head.end;
        ast_if->head.flags = AST_FLAG_COMPILER_GENERATED;
        ast_if->condition  = condition;
        ast_if->then_block = c->block;
        ast_if->else_ifs   = da_init(1, sizeof(AstIf *));
        if (first == NULL) {
            first = ast_if;
            da_append(&lowered->statements, first);
        } else {
            da_append(&first->else_ifs, ast_if);
        }
    }

    bool ok = check_block(typer, lowered);
    typer->current_scope = scope_before;
    if (!ok) return false;

    bool has_else = sw->cases.count > 0 && ((AstCase **)sw->cases.items)[sw->cases.count - 1]->is_else;
    sw->is_exhaustive = has_else;
    if (!has_else && sw->is_expression) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)sw->subject, "A switch expression on an interface needs an else, as any type can be a %s", interface->head.name);
        return false;
    }
    return true;
}

// The dotted name of a type in a case, e.g QueryError or dbms.QueryError, or NULL
static char *case_type_name(AstExpr *named) {
    if (named->head.kind == AST_LITERAL && ((AstLiteral *)named)->kind == LITERAL_IDENTIFIER) {
        return ((AstLiteral *)named)->as.value.identifier.name;
    }
    if (named->head.kind == AST_MEMBER_ACCESS) {
        AstMemberAccess *ma = (AstMemberAccess *)named;
        char *left = case_type_name(ma->left);
        char *right = case_type_name(ma->right);
        if (!left || !right) return NULL;
        size_t length = strlen(left) + strlen(right) + 2;
        char *name = malloc(length);
        snprintf(name, length, "%s.%s", left, right);
        return name;
    }
    return NULL;
}

// The type of a case of a switch on an error, e.g the *QueryError of 'case *QueryError { ... }'
static Type *case_error_type(Typer *typer, AstExpr *value) {
    bool is_pointer = value->head.kind == AST_UNARY && ((AstUnary *)value)->operator == OP_POINTER_DEREFERENCE;
    char *type_name = is_pointer ? case_type_name(((AstUnary *)value)->expr) : NULL;
    if (!type_name) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "A case of a switch on an error is a pointer to an error type, e.g case *QueryError { ... }");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "For a kind, e.g NotFound, ask in the else: if err.is(NotFound) { ... }");
        return NULL;
    }
    Type *name = type_alloc(&typer->parser->type_table, sizeof(Type));
    name->head  = value->head;
    name->head.kind = AST_TYPE;
    name->kind  = TYPE_NAME;
    name->name  = type_name;
    Type *pointer = (Type *) generate_pointer_to_type(typer->parser, name);
    pointer->head = value->head;
    pointer->head.kind = AST_TYPE;
    Type *type = resolve_type(typer, pointer);
    if (!type) return NULL;
    if (!is_embedding_error_type(typer, type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "An error is never a %s", text_bold(type_to_str(type)));
        hint_error_embed(typer, error_type(typer), type);
        return NULL;
    }
    return type;
}

// An error as a type, e.g of a case 'case *QueryError': if it or a cause is one, or with 'test' false, that error
static AstCast *make_error_cast(Typer *typer, AstIdentifier *subject, Type *type, bool test, Ast *at) {
    AstCast *cast = make_interface_cast(typer, subject, type, test, at);
    cast->is_error_cast = true;
    return cast;
}

// switch e in err { case *QueryError { ... } else { ... } }: each case asks if the error, or one of its causes, is of
// that type, like 'err as *QueryError', and declares e as a pointer of that type. The first case that is one is taken.
// A null error, or one of no case, goes to the else. Any error can be of another type, so only an else handles all
bool check_error_switch(Typer *typer, AstSwitch *sw, AstIdentifier *subject, AstBlock *lowered, AstBlock *scope_before) {
    AstIf *first = NULL;
    for (int i = 0; i < sw->cases.count; i++) {
        AstCase *c = ((AstCase **)sw->cases.items)[i];
        if (c->is_else) {
            if (first) first->else_block = c->block;
            else       da_append(&lowered->statements, c->block);
            break;
        }

        AstExpr *condition = NULL;
        Type    *only      = NULL;
        for (int j = 0; j < c->values.count; j++) {
            AstExpr *value = ((AstExpr **)c->values.items)[j];
            Type *type = case_error_type(typer, value);
            if (!type) { typer->current_scope = scope_before; return false; }
            only = type;
            AstExpr *test = (AstExpr *)make_error_cast(typer, subject, type, true, (Ast *)value);
            condition = condition ? (AstExpr *)make_binary(typer, TOKEN_LOGICAL_OR, condition, test, (Ast *)value) : test;
        }

        if (sw->binding.type != TOKEN_NONE) {
            // One type: a pointer of it. More: the error itself
            AstExpr *value = c->values.count == 1 ? (AstExpr *)make_error_cast(typer, subject, only, false, (Ast *)c)
                                                  : (AstExpr *)make_resolved_identifier_literal(typer, subject, (Ast *)c);
            if (!declare_switch_binding(typer, sw, c, value)) { typer->current_scope = scope_before; return false; }
        }

        AstIf *ast_if      = ast_allocate(typer->parser, sizeof(AstIf));
        ast_if->head.kind  = AST_IF;
        ast_if->head.file  = c->head.file;
        ast_if->head.start = c->head.start;
        ast_if->head.end   = c->head.end;
        ast_if->head.flags = AST_FLAG_COMPILER_GENERATED;
        ast_if->condition  = condition;
        ast_if->then_block = c->block;
        ast_if->else_ifs   = da_init(1, sizeof(AstIf *));
        if (first == NULL) {
            first = ast_if;
            da_append(&lowered->statements, first);
        } else {
            da_append(&first->else_ifs, ast_if);
        }
    }

    bool ok = check_block(typer, lowered);
    typer->current_scope = scope_before;
    if (!ok) return false;

    bool has_else = sw->cases.count > 0 && ((AstCase **)sw->cases.items)[sw->cases.count - 1]->is_else;
    sw->is_exhaustive = has_else;
    if (!has_else && sw->is_expression) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)sw->subject, "A switch expression on an error needs an else, as an error can be of any type, or null");
        return false;
    }
    return true;
}

// choice := switch x { case 1 => "icecream"; else => "mango"; }. The switch gives the type that is wanted, or the type of its first case
Type *check_switch_expression(Typer *typer, AstSwitch *sw, Type *ctx_type) {
    if (sw->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) return sw->result_type;

    if (ctx_type && ctx_type->kind != TYPE_ANY && !is_untyped_type(ctx_type)) {
        sw->result_type = ctx_type;
    }
    if (!check_switch(typer, sw)) return NULL;

    sw->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    sw->head.type = sw->result_type;
    return sw->result_type;
}

// The value of a case of a switch expression has the type of the switch
bool check_switch_arm(Typer *typer, AstSwitchArm *arm) {
    AstSwitch *sw = arm->owner;

    Type *type = check_expression(typer, arm->value, sw->result_type);
    if (!type) return false;

    if (sw->result_type == NULL) {
        // The first case decides, like 'x := value;'
        if (is_untyped_type(type) && type->kind == TYPE_INTEGER)    type = solidify_untyped_expr(arm->value, type);
        else if (is_untyped_type(type) && type->kind == TYPE_FLOAT) type = primitive_type(PRIMITIVE_FLOAT);
        if (type->kind == TYPE_VOID) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arm->value, "The case of a switch expression must give a value");
            return false;
        }
        sw->result_type = type;
        return true;
    }

    if (!leads_to_integer_overflow(typer, sw->result_type, arm->value)) return false;

    // An untyped number, e.g a literal or a constant, becomes the number type of the switch. It was checked to fit above
    if (is_untyped_type(arm->value->type) && (sw->result_type->kind == TYPE_INTEGER || sw->result_type->kind == TYPE_FLOAT)) {
        if (arm->value->type->kind == TYPE_FLOAT && sw->result_type->kind == TYPE_INTEGER) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arm->value, sw->is_if_then ? "This gives a float, but the if-then gives a %s" : "This case gives a float, but the switch gives a %s", type_to_str(sw->result_type));
            return false;
        }
        return true;
    }

    if (!types_are_equal(sw->result_type, arm->value->type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arm->value, sw->is_if_then ? "This gives a %s, but the if-then gives a %s (the value after then)" : "This case gives a %s, but the switch gives a %s", type_to_str(arm->value->type), type_to_str(sw->result_type));
        return false;
    }
    return true;
}

// A switch that handles every value of an enum, without an else, gets one that throws a Panic, e.g '9 isn't a value of
// Status'. An enum always holds one of its values (checked casts, and the first value as the default of an enum without 0),
// so it only runs for memory written by hand, e.g with mem.copy or by C. Without it, no case would run
static bool add_enum_switch_else(Typer *typer, AstSwitch *sw, AstIdentifier *subject, AstIf *first, AstBlock *lowered, AstBlock *scope_before) {
    Parser *parser = typer->parser;
    if (((TypeEnum *)subject->type)->node->is_flags) return true; // Any combination of flags is a value, and a case is one of them
    AstFile *errors_file = parser->errors_file;
    AstIdentifier *panic = errors_file ? find_identifier_in_scope(errors_file->scope, "panicEnumSwitch") : NULL;
    if (panic == NULL) return true; // e.g a file of the prelude below errors.sd

    Ast *at = (Ast *)sw->subject;
    AstExpr *value = (AstExpr *)make_resolved_identifier_literal(typer, subject, at);
    AstExpr *boxed = (AstExpr *)generate_cast_to_any(typer, value);

    AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
    call->head.head       = *at;
    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    call->expression      = (AstExpr *)make_resolved_identifier_literal(typer, panic, at);
    call->arguments       = da_init(1, sizeof(AstArgument *));
    call->paren_start_token.start = at->end;
    call->paren_start_token.end   = at->end;
    AstArgument *argument = generate_argument_from_expr(typer, boxed);
    da_append(&call->arguments, argument);

    AstExprStmt *stmt = ast_allocate(parser, sizeof(AstExprStmt));
    stmt->head.head       = *at;
    stmt->head.head.kind  = AST_EXPR_STMT;
    stmt->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    stmt->expr            = (AstExpr *)call;

    AstBlock *block = ast_allocate(parser, sizeof(AstBlock));
    block->head       = *at;
    block->head.kind  = AST_BLOCK;
    block->head.flags = AST_FLAG_COMPILER_GENERATED;
    block->kind       = BLOCK_IMPERATIVE;
    block->parent     = lowered;
    block->statements = da_init(1, sizeof(Ast *));
    block->identifiers = da_init(1, sizeof(AstIdentifier *));
    block->enclosing_function = lowered->enclosing_function;
    da_append(&block->statements, stmt);

    typer->current_scope = lowered;
    bool ok = check_block(typer, block);
    typer->current_scope = scope_before;
    if (!ok) return false;

    if (first) first->else_block = block;
    else       da_append(&lowered->statements, block);
    return true;
}

bool check_switch(Typer *typer, AstSwitch *sw) {
    Parser *parser = typer->parser;

    for (int i = 0; i < sw->cases.count; i++) {
        AstCase *c = ((AstCase **)sw->cases.items)[i];
        if (c->is_else && i != sw->cases.count - 1) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)c, "The else of a switch must be its last case");
            return false;
        }
    }

    AstBlock *scope_before = typer->current_scope;
    parser->current_scope  = typer->current_scope;
    AstBlock *lowered      = new_block(parser, BLOCK_IMPERATIVE);
    parser->current_scope  = scope_before;
    lowered->head.file          = sw->head.head.file;
    lowered->head.start         = sw->head.head.start;
    lowered->head.end           = sw->head.head.end;
    lowered->enclosing_function = scope_before->enclosing_function;
    sw->lowered = lowered;
    typer->current_scope = lowered;

    // The value is evaluated once, into a hidden local
    AstIdentifier *subject = NULL;
    if (sw->subject) {
        char *name = malloc(32);
        snprintf(name, 32, "$switch%d", typer->next_hidden_local_id++);

        subject = ast_allocate(parser, sizeof(AstIdentifier));
        subject->head.kind  = AST_IDENTIFIER;
        subject->head.file  = sw->head.head.file;
        subject->head.start = sw->subject->head.start;
        subject->head.end   = sw->subject->head.end;
        subject->name       = name;
        subject->scope      = lowered;

        AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
        decl->head.kind  = AST_DECLARATION;
        decl->head.file  = sw->head.head.file;
        decl->head.start = sw->subject->head.start;
        decl->head.end   = sw->subject->head.end;
        decl->head.flags = AST_FLAG_COMPILER_GENERATED;
        decl->idents     = da_init(1, sizeof(AstIdentifier *));
        decl->values     = da_init(1, sizeof(AstExpr *));
        decl->flags      = DECLARATION_INFER | DECLARATION_IS_COMPILER_GENERATED;
        da_append(&decl->idents, subject);
        da_append(&decl->values, sw->subject);
        subject->decl = decl;

        da_append(&lowered->identifiers, subject);
        da_append(&lowered->statements, decl);
        if (!check_statement(typer, (Ast *)decl)) return false;
        if (sw->is_if_then && subject->type->kind != TYPE_BOOL) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)sw->subject, "The condition of an if-then expression is a bool, and this is a %s", type_to_str(subject->type));
            typer->current_scope = scope_before;
            return false;
        }
    }

    // A switch on a union, or a pointer to one
    TypeStruct *union_type = NULL;
    bool        by_pointer = false;
    if (subject) {
        Type *type = subject->type;
        if (type->kind == TYPE_POINTER) {
            type = ((TypePointer *)type)->pointer_to;
            by_pointer = true;
        }
        if (type->kind == TYPE_STRUCT && ((TypeStruct *)type)->node->is_union) {
            union_type = (TypeStruct *)type;
        } else {
            by_pointer = false;
        }
    }

    if (union_type) {
        return check_union_switch(typer, sw, subject, union_type, by_pointer, lowered, scope_before);
    }
    if (subject && is_interface_type(subject->type)) {
        return check_interface_switch(typer, sw, subject, (TypeStruct *)subject->type, lowered, scope_before);
    }
    if (subject && is_error_type(typer, subject->type)) {
        return check_error_switch(typer, sw, subject, lowered, scope_before);
    }

    if (sw->binding.type != TOKEN_NONE) {
        report_error_token(parser, LABEL_ERROR, sw->binding, "Only a switch on a union, an interface or an error can give its value a name");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g switch v in shape { case .circle { ... } }");
        return false;
    }

    // switch x.kind of a kind enum: each case compares x.kind, so that it narrows x, e.g case .struct { x.members }. A case
    // of a group, e.g case .expr, takes the values that the other cases don't name, so it comes after them
    AstIdentifier *kind_of = NULL;
    char          *kind_member = NULL;
    if (subject && subject->type->kind == TYPE_ENUM && ((TypeEnum *)subject->type)->node && ((TypeEnum *)subject->type)->node->has_subtypes &&
        sw->subject->head.kind == AST_MEMBER_ACCESS && kind_holder_variable(((AstMemberAccess *)sw->subject)->left)) {
        AstMemberAccess *ma = (AstMemberAccess *)sw->subject;
        kind_of     = ((AstLiteral *)kind_holder_variable(ma->left))->as.value.identifier.resolved_identifier;
        kind_member = ((AstLiteral *)ma->right)->as.value.identifier.name;
    }
    // The cases of values first, then those of groups, the groups inside others first, e.g .literal before .expr
    int *order = malloc((sw->cases.count + 1) * sizeof(int));
    int *rank  = malloc((sw->cases.count + 1) * sizeof(int));
    int  order_count = 0;
    for (int i = 0; i < sw->cases.count; i++) {
        AstCase *c = ((AstCase **)sw->cases.items)[i];
        if (c->is_else) continue;
        int r = INT_MAX;
        for (int j = 0; subject && subject->type->kind == TYPE_ENUM && ((TypeEnum *)subject->type)->node && j < c->values.count; j++) {
            AstExpr *value = ((AstExpr **)c->values.items)[j];
            if (value->head.kind != AST_ENUM_LITERAL) continue;
            AstEnum *ast_enum = ((TypeEnum *)subject->type)->node;
            char *name = ((AstEnumLiteral *)value)->identifier->name;
            AstEnumerator *group = find_enum_member(ast_enum, name) ? NULL : find_enum_group(ast_enum, name);
            if (group && group->depth < r) r = group->depth;
        }
        int at = order_count++;
        while (at > 0 && rank[at - 1] < r) { order[at] = order[at - 1]; rank[at] = rank[at - 1]; at--; }
        order[at] = i; rank[at] = r;
    }
    free(rank);
    for (int i = 0; i < sw->cases.count; i++) {
        if (((AstCase **)sw->cases.items)[i]->is_else) order[order_count++] = i;
    }

    // The chain of ifs
    AstIf *first = NULL;
    for (int o = 0; o < order_count; o++) {
        AstCase *c = ((AstCase **)sw->cases.items)[order[o]];
        if (c->is_else) {
            if (first) first->else_block = c->block;
            else       da_append(&lowered->statements, c->block);
            break;
        }

        AstExpr *condition = NULL;
        for (int j = 0; j < c->values.count; j++) {
            AstExpr *value = ((AstExpr **)c->values.items)[j];
            AstExpr *test  = kind_of ? (AstExpr *)make_binary(typer, TOKEN_DOUBLE_EQUAL, member_of_local(typer, kind_of, kind_member, (Ast *)value), value, (Ast *)value)
                                     : case_condition(typer, sw, subject, value);
            if (!test) return false;
            condition = condition ? (AstExpr *)make_binary(typer, TOKEN_LOGICAL_OR, condition, test, (Ast *)value) : test;
        }

        AstIf *ast_if      = ast_allocate(parser, sizeof(AstIf));
        ast_if->head.kind  = AST_IF;
        ast_if->head.file  = c->head.file;
        ast_if->head.start = c->head.start;
        ast_if->head.end   = c->head.end;
        ast_if->head.flags = AST_FLAG_COMPILER_GENERATED;
        ast_if->condition  = condition;
        ast_if->then_block = c->block;
        ast_if->else_ifs   = da_init(1, sizeof(AstIf *));

        if (first == NULL) {
            first = ast_if;
            da_append(&lowered->statements, first);
        } else {
            da_append(&first->else_ifs, ast_if);
        }
    }

    free(order);
    bool ok = check_block(typer, lowered);
    typer->current_scope = scope_before;
    if (!ok) return false;

    // Values that are handled twice, and the values of an enum that are not handled
    bool has_else = sw->cases.count > 0 && ((AstCase **)sw->cases.items)[sw->cases.count - 1]->is_else;
    DynamicArray seen = da_init(8, sizeof(int64_t));
    for (int i = 0; i < sw->cases.count; i++) {
        AstCase *c = ((AstCase **)sw->cases.items)[i];
        for (int j = 0; j < c->values.count && subject; j++) {
            AstExpr *value = ((AstExpr **)c->values.items)[j];
            int64_t constant;
            if (!case_constant(value, &constant)) continue;
            for (int k = 0; k < seen.count; k++) {
                if (((int64_t *)seen.items)[k] == constant) {
                    report_error_ast(parser, LABEL_ERROR, (Ast *)value, "This value is handled by an earlier case of the switch");
                    return false;
                }
            }
            da_append(&seen, constant);
        }
    }

    sw->is_exhaustive = has_else || (subject && subject->type->kind == TYPE_ENUM); // Every value of an enum is handled, or it is an error below
    if (sw->is_expression && !has_else && !(subject && subject->type->kind == TYPE_ENUM)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)sw, "A switch that gives a value needs an else, so that it has a value when no case matches");
        return false;
    }

    if (subject && subject->type->kind == TYPE_ENUM && !has_else) {
        AstEnum *node = ((TypeEnum *)subject->type)->node;
        StringBuilder missing = sb_init(32);
        int missing_count = 0;
        // A case of a group handles the values in it
        for (int i = 0; i < sw->cases.count; i++) {
            AstCase *c = ((AstCase **)sw->cases.items)[i];
            for (int j = 0; j < c->values.count; j++) {
                AstExpr *value = ((AstExpr **)c->values.items)[j];
                if (value->head.kind != AST_ENUM_LITERAL || !((AstEnumLiteral *)value)->enum_member || !((AstEnumLiteral *)value)->enum_member->is_group) continue;
                AstEnumerator *group = ((AstEnumLiteral *)value)->enum_member;
                for (int k = 0; k < node->enumerators.count; k++) {
                    AstEnumerator *etor = ((AstEnumerator **)node->enumerators.items)[k];
                    int64_t v = etor->value;
                    if (in_enum_group(etor, group)) da_append(&seen, v);
                }
            }
        }
        for (int i = 0; i < node->enumerators.count; i++) {
            AstEnumerator *etor = ((AstEnumerator **)node->enumerators.items)[i];
            bool handled = false;
            for (int k = 0; k < seen.count; k++) {
                if (((int64_t *)seen.items)[k] == etor->value) handled = true;
            }
            if (handled) continue;
            if (missing_count > 0) sb_append(&missing, ", ");
            sb_append(&missing, ".%s", etor->name);
            missing_count++;
        }
        if (missing_count > 0) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)sw->subject, "The switch doesn't handle %s of %s", sb_to_string(&missing), type_to_str(subject->type));
            report_error_ast(parser, LABEL_HINT, NULL, "Add a case for %s, or an else", missing_count == 1 ? "it" : "them");
            return false;
        }
        if (!add_enum_switch_else(typer, sw, subject, first, lowered, scope_before)) return false;
    }
    da_free(&seen);
    return true;
}

static bool check_if_blocks(Typer *typer, AstIf *ast_if);

static bool check_if_narrowed(Typer *typer, AstIf *ast_if);

// The narrowings of the conditions of an if last until its end
bool check_if(Typer *typer, AstIf *ast_if) {
    int narrowings_before = typer->narrowings.count;
    bool ok = check_if_narrowed(typer, ast_if);
    pop_narrowings(typer, narrowings_before);
    return ok;
}

static bool check_if_narrowed(Typer *typer, AstIf *ast_if) {
    // A condition that is known while compiling, e.g c.kind == .binary of a Code c: only the branch that runs is checked
    // It narrows like any if, e.g c is an *ast.Function after c.kind == .function
    bool value;
    int narrowings_before = typer->narrowings.count;
    while (fold_condition(typer, ast_if->condition, &value)) {
        if (value) {
            ast_if->is_known    = true;
            ast_if->known_block = ast_if->then_block;
            push_narrowings(typer, ast_if->condition, true);
            bool ok = check_block(typer, ast_if->then_block);
            pop_narrowings(typer, narrowings_before);
            return ok;
        }
        push_narrowings(typer, ast_if->condition, false);
        if (ast_if->else_ifs.count == 0) {
            ast_if->is_known    = true;
            ast_if->known_block = ast_if->else_block;
            bool ok = ast_if->else_block ? check_block(typer, ast_if->else_block) : true;
            pop_narrowings(typer, narrowings_before);
            return ok;
        }
        // The first else if is the if
        AstIf *next = ((AstIf **)ast_if->else_ifs.items)[0];
        ast_if->condition  = next->condition;
        ast_if->then_block = next->then_block;
        memmove(ast_if->else_ifs.items, (AstIf **)ast_if->else_ifs.items + 1, (ast_if->else_ifs.count - 1) * sizeof(AstIf *));
        ast_if->else_ifs.count -= 1;
    }
    // An else if that is known: one that is false is left out, and one that is true is the else
    for (int i = 0; i < ast_if->else_ifs.count; i++) {
        AstIf *else_if = ((AstIf **)ast_if->else_ifs.items)[i];
        if (!fold_condition(typer, else_if->condition, &value)) continue;
        if (value) {
            ast_if->else_block     = else_if->then_block;
            ast_if->else_ifs.count = i;
            break;
        }
        memmove((AstIf **)ast_if->else_ifs.items + i, (AstIf **)ast_if->else_ifs.items + i + 1, (ast_if->else_ifs.count - i - 1) * sizeof(AstIf *));
        ast_if->else_ifs.count -= 1;
        i -= 1;
    }

    Type *condition_type = check_expression(typer, ast_if->condition, NULL);
    if (!condition_type) return NULL;
    if (!check_condition_type(typer, ast_if->condition, condition_type)) return false;

    typer->runtime_branch_depth++;
    bool ok = check_if_blocks(typer, ast_if);
    typer->runtime_branch_depth--;
    return ok;
}

static bool check_if_blocks(Typer *typer, AstIf *ast_if) {
    // A check of a kind narrows in the block where it is true, and in the else ifs and the else where it is false
    int narrowed = typer->narrowings.count;
    push_narrowings(typer, ast_if->condition, true);
    bool ok = check_block(typer, ast_if->then_block);
    pop_narrowings(typer, narrowed);
    if (!ok) return false;

    push_narrowings(typer, ast_if->condition, false);
    for (int i = 0; i < ast_if->else_ifs.count; i++) {
        AstIf *else_if = da_get_deref(ast_if->else_ifs, i);
        ok = check_statement(typer, (Ast *)(else_if));
        if (!ok) { pop_narrowings(typer, narrowed); return false; }
    }
    if (ast_if->else_block) {
        ok = check_block(typer, ast_if->else_block);
        if (!ok) { pop_narrowings(typer, narrowed); return false; }
    }
    pop_narrowings(typer, narrowed);
    return true;
}


// A C function takes a function pointer, which can't be a closure: C can't pass its captures (docs/closures.md)
static bool check_closures_for_c(Typer *typer, AstFunctionCall *call) {
    AstFunctionDefn *callee = call->func_defn;
    if (!callee || !(callee->is_extern || callee->calling_convention == CALLING_CONV_MSVC)) return true;
    for (int i = 0; i < call->arguments.count; i++) {
        AstExpr *value = ((AstArgument **)call->arguments.items)[i]->value;
        if (!is_frame_closure(typer, value)) continue;
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "This lambda captures variables, which a C function can't take");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Pass the state through the argument that the C function gives the callback, e.g a *void");
        return false;
    }
    return true;
}

// Closures keep their captures in the frame of the function that made them (docs/closures.md). A lambda with captures, or
// a local that was given one, can't leave the function, unless escape() copies its captures
static AstIdentifier *closure_local(Typer *typer, AstExpr *expr) {
    if (!is_literal_identifier(expr)) return NULL;
    AstIdentifier *ident = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)expr)->as.value.identifier.name);
    return ident && ident->holds_frame_closure ? ident : NULL;
}

static bool is_frame_closure(Typer *typer, AstExpr *expr) {
    if (expr == NULL) return false;
    if (expr->head.kind == AST_FUNCTION_DEFN) return ((AstFunctionDefn *)expr)->captures.count > 0;
    return closure_local(typer, expr) != NULL;
}

static void report_frame_closure(Typer *typer, AstExpr *expr, const char *where) {
    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "This lambda captures variables, and can't %s, as its captures are in the frame of this function", where);
    report_error_ast(typer->parser, LABEL_HINT, NULL, "Copy its captures with escape(...), e.g escape(x => x + n)");
}

static bool check_closure_declaration(Typer *typer, AstDeclaration *decl) {
    if (decl->flags & DECLARATION_CONSTANT) return true;
    for (int i = 0; i < decl->idents.count && i < decl->values.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
        AstExpr *value = ((AstExpr **)decl->values.items)[i];
        if (!is_frame_closure(typer, value)) continue;
        if (ident->flags & IDENTIFIER_IS_GLOBAL) { report_frame_closure(typer, value, "be the value of a global"); return false; }
        ident->holds_frame_closure = true;
    }
    return true;
}

static bool check_closure_assignment(Typer *typer, AstAssignment *assign) {
    if (!is_frame_closure(typer, assign->expr)) return true;
    AstExpr *place = assign->lhs->replacement ? assign->lhs->replacement : assign->lhs;
    if (is_literal_identifier(place)) {
        AstIdentifier *ident = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)place)->as.value.identifier.name);
        AstIdentifier *declared = ident && ident->imported_from ? ident->imported_from : ident;
        if (declared && (declared->flags & IDENTIFIER_IS_GLOBAL)) { report_frame_closure(typer, assign->expr, "be stored in a global"); return false; }
        if (ident) ident->holds_frame_closure = true;
        return true;
    }
    // A place in memory through a pointer, e.g button.onClick = () => ..., can outlive the function
    if (place_variable(typer, place) == NULL) { report_frame_closure(typer, assign->expr, "be stored through a pointer"); return false; }
    return true;
}

static bool check_closure_return(Typer *typer, AstReturn *ast_return) {
    for (int i = 0; i < ast_return->values.count; i++) {
        AstExpr *value = ((AstExpr **)ast_return->values.items)[i];
        // The expression of a short lambda is its own return, which is fine: what it returns isn't the lambda itself
        if (is_frame_closure(typer, value)) { report_frame_closure(typer, value, "be returned"); return false; }
    }
    return true;
}

bool check_statement(Typer *typer, Ast *stmt) {

    // When doing sizing of a function, we sometimes reserve temporary space for array literals
    // and struct literals, but we try and avoid it if we are declaring a new variable. Therefore
    // this "flag" is used to reduce temporary sizing
    typer->inside_declaration = NULL;

    // Each statement might reserve a chunk of memory for temporary values such as function arguments and return values.
    // This call limits the lifetime of the temporary storage to that of a single statement.
    reset_temporary_storage(typer->enclosing_function);

    switch (stmt->kind) {
    case AST_IMPORT:            return check_import(typer, (AstImport *)(stmt));
    case AST_EXTERN:            return check_extern(typer, (AstExtern *)(stmt));
    case AST_BLOCK:             return check_block(typer, (AstBlock *)(stmt));
    case AST_DECLARATION: {
        bool known = false;   // b := c as *ast.BinaryExpr of a Code c
        if (!check_known_declaration(typer, (AstDeclaration *)stmt, &known)) return false;
        if (known) return true;
        return check_declaration(typer, (AstDeclaration *)(stmt)) && check_closure_declaration(typer, (AstDeclaration *)(stmt));
    }
    case AST_ASSIGNMENT:        return check_assignment(typer, (AstAssignment *)(stmt)) && check_closure_assignment(typer, (AstAssignment *)(stmt));
    case AST_STRUCT:            return check_struct_statement(typer, (AstStruct *)(stmt));
    case AST_ENUM:              return check_enum_defn(typer, (AstEnum *)stmt);
    case AST_FOR:               { typer->runtime_branch_depth++; bool ok = check_for(typer, (AstFor *)(stmt));     typer->runtime_branch_depth--; return ok; }
    case AST_WHILE:             { typer->runtime_branch_depth++; bool ok = check_while(typer, (AstWhile *)(stmt)); typer->runtime_branch_depth--; return ok; }
    case AST_BREAK_OR_CONTINUE: return check_break_or_continue(typer, (AstBreakOrContinue *)(stmt));
    case AST_EXPR_STMT:         return check_expr_stmt(typer, (AstExprStmt *)(stmt));
    case AST_RUN:               return check_run(typer, (AstRun *)(stmt)) != NULL; // eval ... at the top of a file
    case AST_INSERT:            return check_insert(typer, (AstInsert *)(stmt), NULL) != NULL;
    case AST_RETURN:            return check_return(typer, (AstReturn *)(stmt)) && check_closure_return(typer, (AstReturn *)(stmt));
    case AST_DEFER:             return check_defer(typer, (AstDefer *)(stmt));
    case AST_TRY:               return check_try(typer, (AstTry *)(stmt));
    case AST_THROW:             return check_throw(typer, (AstThrow *)(stmt));
    case AST_IF:                return check_if(typer, (AstIf *)(stmt));
    case AST_SWITCH:            { typer->runtime_branch_depth++; bool ok = check_switch(typer, (AstSwitch *)(stmt)); typer->runtime_branch_depth--; return ok; }
    case AST_SWITCH_ARM:        return check_switch_arm(typer, (AstSwitchArm *)(stmt));
    default:
        XXX;
    }
}

bool check_break_or_continue(Typer *typer, AstBreakOrContinue *boc) {
    if (!typer->enclosing_loop) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(boc), "%s is only allowed inside for-loops or while-loops", boc->token.type ==TOKEN_BREAK ? "break" : "continue");
        return false;
    }

    boc->enclosing_loop = typer->enclosing_loop;

    return true;
}

// A deferred statement runs on the way out of its block, so it can't leave it itself: no return in it, and no break or
// continue but of a loop inside it. 'loops' is the number of loops of the defer around the statement
static Ast *leaves_defer(Ast *stmt, int loops) {
    if (stmt == NULL) return NULL;
    switch (stmt->kind) {
    case AST_RETURN: return stmt;
    case AST_BREAK_OR_CONTINUE: return loops == 0 ? stmt : NULL;
    case AST_BLOCK: {
        AstBlock *block = (AstBlock *)stmt;
        for (int i = 0; i < block->statements.count; i++) {
            Ast *found = leaves_defer(((Ast **)block->statements.items)[i], loops);
            if (found) return found;
        }
        return NULL;
    }
    case AST_IF: {
        AstIf *ast_if = (AstIf *)stmt;
        Ast *found = leaves_defer((Ast *)ast_if->then_block, loops);
        for (int i = 0; !found && i < ast_if->else_ifs.count; i++) found = leaves_defer(((Ast **)ast_if->else_ifs.items)[i], loops);
        if (!found) found = leaves_defer((Ast *)ast_if->else_block, loops);
        return found;
    }
    case AST_FOR:   return ((AstFor *)stmt)->unrolled ? leaves_defer((Ast *)((AstFor *)stmt)->unrolled, loops) : leaves_defer((Ast *)((AstFor *)stmt)->body, loops + 1);
    case AST_WHILE: return leaves_defer((Ast *)((AstWhile *)stmt)->body, loops + 1);
    default: return NULL;
    }
}

//
// Errors (std/prelude/errors.sd): try, catch and throw, and the calls whose error isn't taken, which throw it
//

// The type 'error' of the prelude, a *Error
static Type *error_type(Typer *typer) {
    AstFile *file = typer->parser->errors_file;
    if (file == NULL) return NULL;
    AstIdentifier *ident = find_identifier_in_scope(file->scope, "error");
    if (ident == NULL || is_poisoned(ident)) return NULL;
    if (ident->decl && !(ident->flags & IDENTIFIER_IS_RESOLVED) && !check_declaration_of(typer, ident)) return NULL;
    if (ident->decl && (ident->decl->head.flags & AST_FLAG_HAS_ERRORS)) return NULL; // e.g a prelude with errors
    Type *type = ident->type;
    return type && type->kind == TYPE_POINTER ? type : NULL;
}

// c.string of std/c/cstring.sd: a struct of the pointer to the bytes of a string of C
bool is_c_string_type(Type *type) {
    if (type == NULL || type->kind != TYPE_STRUCT) return false;
    AstStruct *node = ((TypeStruct *)type)->node;
    if (node == NULL || node->identifier == NULL || strcmp(node->identifier->name, "string") != 0) return false;
    AstFile *file = node->head.file;
    return file && file->ns && strcmp(file->ns->name, "c") == 0;
}

// A string where a c.string is wanted, e.g puts(name). Only a literal ends with a 0 for sure
static void hint_c_string(Typer *typer, Type *wanted, Type *given) {
    if (!is_c_string_type(wanted) || given->kind != TYPE_STRING) return;
    report_error_ast(typer->parser, LABEL_HINT, NULL, "A string doesn't have to end with a 0, so it isn't a c.string. Make one with .toCString(), and .free() it after the call");
}

bool is_error_type(Typer *typer, Type *type) {
    if (type == NULL || type->kind != TYPE_POINTER) return false;
    Type *to = ((TypePointer *)type)->pointer_to;
    if (to->kind != TYPE_STRUCT) return false;
    AstStruct *node = ((TypeStruct *)to)->node;
    return node && node->head.file == typer->parser->errors_file && node->identifier && strcmp(node->identifier->name, "Error") == 0;
}

// A pointer to a struct that embeds Error, e.g a *QueryError of 'QueryError :: struct { @embed base: Error; sql: string; }'.
// It converts to an error
// A *Plain where an error is wanted: an error type of its own embeds Error
static bool is_error_kind_type(Typer *typer, Type *type);

static void hint_error_embed(Typer *typer, Type *wanted, Type *given) {
    if (is_error_kind_type(typer, wanted) && given && given->kind == TYPE_STRUCT) {
        TypePointer pointer = {0};
        pointer.head.kind  = TYPE_POINTER;
        pointer.pointer_to = given;
        if (is_embedding_error_type(typer, (Type *)&pointer)) {
            report_error_ast(typer->parser, LABEL_HINT, NULL, "%s is an error type, so an error of it is made with errors.typed(%s{...}, \"...\"), and then err.is(%s) tells", text_bold(type_to_str(given)), type_to_str(given), type_to_str(given));
        }
        return;
    }
    if (!is_error_type(typer, wanted) || given == NULL || given->kind != TYPE_POINTER) return;
    Type *to = ((TypePointer *)given)->pointer_to;
    if (to->kind != TYPE_STRUCT || is_error_type(typer, given)) return;
    report_error_ast(typer->parser, LABEL_HINT, NULL, "%s isn't an error. An error type of its own embeds Error: give it a member '@embed base: Error;'", text_bold(type_to_str(to)));
}

// The ErrorKind of the prelude, of err.is(kind)
static bool is_error_kind_type(Typer *typer, Type *type) {
    if (type == NULL || type->kind != TYPE_STRUCT) return false;
    AstStruct *node = ((TypeStruct *)type)->node;
    return node && node->head.file == typer->parser->errors_file && node->identifier && strcmp(node->identifier->name, "ErrorKind") == 0;
}

// The name of an error type of its own where an ErrorKind is wanted, e.g QueryError or dbms.QueryError of
// err.is(QueryError), as ErrorKind{"QueryError"}: errors.typed gives an error the name of its type as its kind. Else NULL
static AstExpr *error_kind_of_type_name(Typer *typer, AstExpr *expr, Type *wanted) {
    if (!is_error_kind_type(typer, wanted) || expr->type == NULL || expr->type->kind != TYPE_STRUCT) return NULL;
    AstExpr *name = expr->head.kind == AST_MEMBER_ACCESS ? ((AstMemberAccess *)expr)->right : expr;
    if (!is_literal_identifier(name)) return NULL;
    AstIdentifier *ident = ((AstLiteral *)name)->as.value.identifier.resolved_identifier;
    if (ident == NULL) ident = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)name)->as.value.identifier.name);
    if (expr->head.kind == AST_LITERAL && (ident == NULL || !(ident->flags & IDENTIFIER_IS_NAME_OF_STRUCT))) return NULL;
    if (expr->head.kind == AST_MEMBER_ACCESS && ident != NULL && !(ident->flags & IDENTIFIER_IS_NAME_OF_STRUCT)) return NULL;

    TypePointer pointer = {0};
    pointer.head.kind = TYPE_POINTER;
    pointer.pointer_to = expr->type;
    if (!is_embedding_error_type(typer, (Type *)&pointer)) return NULL;

    TypeStruct *type = (TypeStruct *)expr->type;
    char *text = type->qualified_name ? type->qualified_name : type->head.name;
    AstStructLiteral *literal = ast_allocate(typer->parser, sizeof(AstStructLiteral));
    literal->head.head       = expr->head;
    literal->head.head.kind  = AST_STRUCT_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->explicit_type   = NULL;
    literal->initializers    = da_init(1, sizeof(AstStructInitializer *));
    AstStructInitializer *init = ast_allocate(typer->parser, sizeof(AstStructInitializer));
    init->head      = expr->head;
    init->head.kind = AST_STRUCT_INITIALIZER;
    init->value     = tree_string(typer, text, (Ast *)expr);
    da_append(&literal->initializers, init);
    return (AstExpr *)literal;
}

bool is_embedding_error_type(Typer *typer, Type *type) {
    Type *wanted = error_type(typer);
    if (wanted == NULL || type == NULL || type->kind != TYPE_POINTER) return false;
    Type *outer = ((TypePointer *)type)->pointer_to;
    Type *inner = ((TypePointer *)wanted)->pointer_to;
    if (outer->kind != TYPE_STRUCT || inner->kind != TYPE_STRUCT || outer == inner) return false;
    return embedded_offset((TypeStruct *)outer, (TypeStruct *)inner, 0) >= 0;
}

bool check_try(Typer *typer, AstTry *ast_try) {
    if (!check_block(typer, ast_try->body)) return false;
    Type *type = error_type(typer);
    if (type == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ast_try, "Compiler Error: The type error of the prelude isn't loaded");
        return false;
    }
    ast_try->error->type   = type;
    ast_try->error->flags |= IDENTIFIER_IS_RESOLVED;
    if (typer->enclosing_function) reserve_local_storage(typer->enclosing_function, type->size);
    return check_block(typer, ast_try->handler);
}

bool check_throw(Typer *typer, AstThrow *ast_throw) {
    Type *wanted = error_type(typer);
    Type *type = check_expression(typer, ast_throw->value, wanted);
    if (!type) return false;
    ast_throw->error_type = wanted;
    if (is_error_type(typer, type) || is_embedding_error_type(typer, type)) return true;
    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ast_throw->value, "throw takes an error, not %s", text_bold(type_to_str(type)));
    report_error_ast(typer->parser, LABEL_HINT, NULL, "Make one with errors.make(\"what went wrong: %%\", value), or of a type of its own with errors.typed(MyError{...}, \"...\")");
    return false;
}

bool check_defer(Typer *typer, AstDefer *defer) {
    Ast *leaves = leaves_defer(defer->statement, 0);
    if (leaves) {
        report_error_ast(typer->parser, LABEL_ERROR, leaves, "A deferred statement can't %s, as it runs while its block is left", leaves->kind == AST_RETURN ? "return" : "break or continue the loop around it");
        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)defer, "Here is the defer");
        return false;
    }
    if (defer->statement->kind == AST_DEFER) {
        report_error_ast(typer->parser, LABEL_ERROR, defer->statement, "A defer in a defer would run right away. Put both after the first 'defer' in a block");
        return false;
    }
    if (defer->statement->kind == AST_DECLARATION) {
        report_error_ast(typer->parser, LABEL_ERROR, defer->statement, "A deferred declaration would be gone right after it runs");
        return false;
    }
    return check_statement(typer, defer->statement);
}

// True if every way through the block leaves it: a return, a throw, a break or a continue
static bool always_exits(Ast *stmt) {
    if (always_returns(stmt)) return true;
    if (stmt->kind != AST_BLOCK) return stmt->kind == AST_THROW || stmt->kind == AST_BREAK_OR_CONTINUE;
    AstBlock *block = (AstBlock *)stmt;
    for (int i = 0; i < block->statements.count; i++) {
        Ast *inner = ((Ast **)block->statements.items)[i];
        if (inner->kind == AST_THROW || inner->kind == AST_BREAK_OR_CONTINUE) return true;
    }
    return false;
}

// True if every way through the statement ends in a return, e.g an if with an else, or a switch, where every branch returns
bool always_returns(Ast *stmt) {
    switch (stmt->kind) {
    case AST_RETURN:
        return true;
    case AST_INSERT: {   // insertcode ...: its statements
        AstInsert *insert = (AstInsert *)stmt;
        for (int i = 0; i < insert->statements.count; i++) {
            if (always_returns(((Ast **)insert->statements.items)[i])) return true;
        }
        return false;
    }
    case AST_BLOCK: {
        AstBlock *block = (AstBlock *)stmt;
        for (int i = 0; i < block->statements.count; i++) {
            if (always_returns(((Ast **)block->statements.items)[i])) return true;
        }
        return false;
    }
    case AST_IF: {
        AstIf *ast_if = (AstIf *)stmt;
        if (ast_if->is_known) return ast_if->known_block && always_returns((Ast *)ast_if->known_block);
        if (ast_if->else_block == NULL || !always_returns((Ast *)ast_if->then_block) || !always_returns((Ast *)ast_if->else_block)) return false;
        for (int i = 0; i < ast_if->else_ifs.count; i++) {
            if (!always_returns((Ast *)((AstIf **)ast_if->else_ifs.items)[i]->then_block)) return false;
        }
        return true;
    }
    case AST_SWITCH: {
        AstSwitch *sw = (AstSwitch *)stmt;
        if (!sw->is_exhaustive || sw->cases.count == 0) return false;
        for (int i = 0; i < sw->cases.count; i++) {
            if (!always_returns((Ast *)((AstCase **)sw->cases.items)[i]->block)) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

bool check_if_function_needs_a_return(Typer *typer, AstFunctionDefn *func_defn) {
    // Statements of a file with syntax errors were skipped, e.g a 'return' after a missing '}'
    AstFile *file = func_defn->head.head.file;
    if (file && file->has_syntax_errors) return true;

    bool has_return = always_returns((Ast *)func_defn->body);

    Type *return_type_0 = ((Type **)func_defn->return_types.items)[0];
    if (!has_return && return_type_0->kind != TYPE_VOID && !func_defn->is_extern && !func_defn->is_interface_method && !func_defn->is_lambda) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func_defn, "Function is missing a return");
        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)func_defn, "Every way through the function must end in a return, e.g an if needs an else that returns too");
        return false;
    }

    return true;
}

AstCast *generate_cast_to_any(Typer *typer, AstExpr *expr) {
    if (typer->type_any == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "Compiler Error: Global type 'Any' was not set during typechecking while doing an any cast");
        return NULL;
    }

    // A collection is passed as its elements e.g to fmt.print("%", xs). Not a Map, which print and json show as a map
    if (!is_standard_collection(expr->type, "Map")) {
        AstExpr *slice = collection_as_slice(typer, expr, NULL);
        if (slice) expr = slice;
    }

    AstCast *any_cast = ast_allocate(typer->parser, sizeof(AstCast));
    any_cast->head.head.kind      = AST_CAST;
    any_cast->head.head.start     = expr->head.start;
    any_cast->head.head.end       = expr->head.end;
    any_cast->head.head.file      = expr->head.file;
    any_cast->head.head.flags     = AST_FLAG_COMPILER_GENERATED | expr->head.flags;
    any_cast->head.type           = (Type *) typer->type_any;
    any_cast->cast_to             = (Type *) typer->type_any;
    any_cast->expr                = expr;

    Type *resolved = check_cast(typer, any_cast, any_cast->cast_to);
    if (!resolved) return NULL;

    return any_cast;
}

int compare_argument_index(const void *e1, const void *e2) {
    AstArgument *a = *((AstArgument **)e1);
    AstArgument *b = *((AstArgument **)e2);

    if (a->param_index == b->param_index) {
        return a->vararg_index - b->vararg_index;
    }

    return a->param_index - b->param_index;
}

int compare_struct_initializers(const void *e1, const void *e2) {
    AstStructInitializer *a = *((AstStructInitializer **)e1);
    AstStructInitializer *b = *((AstStructInitializer **)e2);

    return a->member->member_index - b->member->member_index;
}

AstExpr *generate_literal_bool(Parser *parser, bool value) {
    AstLiteral *lit          = ast_allocate(parser, sizeof(AstLiteral));
    lit->head.head.kind      = AST_LITERAL;
    lit->head.head.file      = parser->current_file;
    lit->head.head.flags     = AST_FLAG_COMPILER_GENERATED;
    lit->head.type           = primitive_type(PRIMITIVE_BOOL);
    lit->kind                = LITERAL_BOOLEAN;
    lit->as.value.boolean    = value;
    return (AstExpr *)(lit);
}

AstArgument *generate_argument_from_expr(Typer *typer, AstExpr *expr) {
    AstArgument *arg = ast_allocate(typer->parser, sizeof(AstArgument));
    arg->head.kind   = AST_ARGUMENT;
    arg->head.file   = expr->head.file;
    arg->head.start  = expr->head.start;
    arg->head.end    = expr->head.end;
    arg->head.flags |= AST_FLAG_COMPILER_GENERATED;
    arg->value       = expr;

    return arg;
}

AstUnary *generate_address_of_value(Typer *typer, AstExpr *value) {
    AstUnary *addr_of        = ast_allocate(typer->parser, sizeof(AstUnary));
    addr_of->head.head       = value->head;
    addr_of->head.head.kind  = AST_UNARY;
    addr_of->head.head.flags = value->head.flags | AST_FLAG_COMPILER_GENERATED;
    addr_of->head.type       = (Type *) generate_pointer_to_type(typer->parser, value->type);
    addr_of->operator        = OP_ADDRESS_OF;
    addr_of->expr            = value;
    return addr_of;
}

bool rewrite_as_method_call(Typer *typer, AstFunctionCall *func_call, AstMemberAccess *ma) {
    AstExpr       *recv_arg = ma->left;
    AstIdentifier *recv_param = func_call->func_defn->receiver;

    // @Note: In this block, we don't have full type information on the parameters, so we can only check shallowly if the receiver arg and param matches.

    if ((recv_arg->type->kind == TYPE_POINTER && recv_param->type->kind == TYPE_POINTER) || (recv_arg->type->kind != TYPE_POINTER && recv_param->type->kind != TYPE_POINTER)) {
        // Pointer vs Pointer
        // Value   vs Value
        AstArgument *arg = generate_argument_from_expr(typer, (AstExpr *) ma->left);
        da_insert(&func_call->arguments, arg, 0);
        return true;
    }

    if (recv_arg->type->kind == TYPE_POINTER && recv_param->type->kind != TYPE_POINTER) {
        // Insert a dereference to match
        AstUnary *deref        = ast_allocate(typer->parser, sizeof(AstUnary));
        deref->head.head       = recv_arg->head;
        deref->head.head.kind  = AST_UNARY;
        deref->head.head.flags = AST_FLAG_COMPILER_GENERATED;
        deref->operator        = OP_POINTER_DEREFERENCE;
        deref->expr            = recv_arg;

        Type *type = check_unary(typer, deref, recv_param->type);
        if (!type) return false;

        AstArgument *arg = generate_argument_from_expr(typer, (AstExpr *)deref);
        da_insert(&func_call->arguments, arg, 0);
        return true;
    }

    if (recv_arg->type->kind != TYPE_POINTER && recv_param->type->kind == TYPE_POINTER) {
        // Insert an address-of to match
        AstUnary *addr_of = generate_address_of_value(typer, recv_arg);
        Type *type = check_unary(typer, addr_of, recv_param->type);
        if (!type) return false;

        AstArgument *arg = generate_argument_from_expr(typer, (AstExpr *)addr_of);
        da_insert(&func_call->arguments, arg, 0);
        return true;
    }

    // Let the check_function_call deal with the actual type mismatch
    return true;
}


// The interface of the prelude's collections whose method with a body this is, e.g Sequence of sort, or NULL. Which
// methods are in Iterable and which in Sequence is written in collections/interfaces.sd
const char *interface_giving(Typer *typer, const char *name) {
    Namespace *ns = find_namespace(typer->parser, "collections");
    if (ns == NULL) return NULL;
    for (int f = 0; f < ns->files.count; f++) {
        AstFile *file = ((AstFile **)ns->files.items)[f];
        for (int i = 0; i < file->statements.count; i++) {
            Ast *stmt = ((Ast **)file->statements.items)[i];
            if (stmt->kind != AST_STRUCT || !((AstStruct *)stmt)->is_interface) continue;
            AstStruct *iface = (AstStruct *)stmt;
            for (int j = 0; j < iface->inside_methods.count; j++) {
                AstDeclaration *decl = ((AstDeclaration **)iface->inside_methods.items)[j];
                if (is_given_method_declaration(decl) && strcmp(((AstIdentifier **)decl->idents.items)[0]->name, name) == 0) return iface->identifier->name;
            }
        }
    }
    return NULL;
}

// If the struct implements the interface of the collections of the prelude, e.g Iterable. A Sequence is an Iterable too
bool implements_collection_interface(Typer *typer, TypeStruct *type, const char *name) {
    DynamicArray *interfaces = implemented_interfaces(typer, type, (Type *)type);
    for (int i = 0; i < interfaces->count; i++) {
        TypeStruct *iface = ((TypeStruct **)interfaces->items)[i];
        AstStruct  *node  = iface->node->generic_struct ? iface->node->generic_struct : iface->node;
        const char *have  = node->identifier->name;
        if (node->head.file == NULL || !typer->parser->collections_path || !is_collections_file(typer->parser, node->head.file->absolute_path)) continue;
        if (strcmp(have, name) == 0) return true;
    }
    return false;
}



static AstExpr *make_member_access_of(Typer *typer, AstExpr *left, char *name);
static AstFunctionDefn *find_operator(Typer *typer, int token, Type **operands, int count, AstFunctionDefn **other);
static AstExpr *tree_integer(Typer *typer, long long value, Ast *at);

// A function of the prelude's namespace collections by its name, e.g hashCombine of collections/hash.sd. NULL when
// there is none
static AstIdentifier *collections_function(Typer *typer, char *name) {
    Namespace *ns = find_namespace(typer->parser, "collections");
    if (ns == NULL) return NULL;
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *file = ((AstFile **)ns->files.items)[i];
        AstIdentifier *ident = find_identifier_in_scope(file->scope, name);
        if (ident) return ident;
    }
    return NULL;
}

// A call of a function of the prelude with the arguments, e.g hashCombine(a, b)
static AstFunctionCall *make_prelude_call(Typer *typer, AstIdentifier *function, AstExpr **args, int count, Ast *at) {
    AstFunctionCall *call = ast_allocate(typer->parser, sizeof(AstFunctionCall));
    call->head.head       = *at;
    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    call->expression      = (AstExpr *)make_resolved_identifier_literal(typer, function, at);
    call->arguments       = da_init(count > 0 ? count : 1, sizeof(AstArgument *));
    call->paren_start_token.start = at->end;
    call->paren_start_token.end   = at->end;
    for (int i = 0; i < count; i++) {
        AstArgument *arg = generate_argument_from_expr(typer, args[i]);
        da_append(&call->arguments, arg);
    }
    return call;
}

// x.hash() of a struct that has no method hash: the hashes of its members, combined, so a struct can be the key of a Map
// or a value of a Set without writing one. It agrees with ==, which compares a struct member by member:
//
//     hashCombine(hashCombine(p.x.hash(), p.y.hash()), p.z.hash())
//
// Integers, enums and pointers are hashU64(m as u64); bools, floats, strings and structs their own hash (a struct
// without one gets this too). A receiver that isn't a variable is given to hashMembers(x) of the prelude, whose
// value.hash() is this, so x is computed once. Sets 'handled' when the call is this one, and gives its type, or NULL
// after an error
static Type *default_struct_hash(Typer *typer, AstFunctionCall *call, bool *handled) {
    *handled = false;
    AstMemberAccess *ma = (AstMemberAccess *)call->expression;
    if (!is_literal_identifier(ma->right) || call->arguments.count != 0) return NULL;
    if (strcmp(((AstLiteral *)ma->right)->as.value.identifier.name, "hash") != 0) return NULL;
    if (ma->flags & MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN) return NULL;

    // Not a namespace or a type, e.g geometry.hash() or Point.hash()
    if (is_literal_identifier(ma->left)) {
        AstLiteral *left = (AstLiteral *)ma->left;
        AstIdentifier *named = left->as.value.identifier.resolved_identifier ? left->as.value.identifier.resolved_identifier : lookup_from_scope(typer->parser, typer->current_scope, left->as.value.identifier.name);
        if (named == NULL || (named->flags & IDENTIFIER_IS_NAMESPACE) || identifier_is_type(named)) return NULL;
    }
    if (ma->left->head.kind == AST_MEMBER_ACCESS) {
        bool failed = false;
        AstIdentifier *qualified = resolve_qualified_name(typer, ma->left, &failed);
        if (failed || qualified) return NULL;   // e.g geometry.origin.hash() is checked as usual
    }

    typer->type_name_as_base = true;
    Type *type = check_expression(typer, ma->left, NULL);
    if (!type) { *handled = true; return NULL; }
    if (type->kind == TYPE_POINTER) type = ((TypePointer *)type)->pointer_to;

    // An enum without a method hash: the hash of its number, hashU64(e as u64)
    if (type && type->kind == TYPE_ENUM && ma->left->type->kind == TYPE_ENUM) {
        TypeStruct *holder = method_holder_of(typer, type);
        if (holder && get_struct_method(holder->node, "hash")) return NULL;
        AstIdentifier *mix = collections_function(typer, "hashU64");
        if (!mix) return NULL;
        *handled = true;
        AstCast *cast = ast_allocate(typer->parser, sizeof(AstCast));
        cast->head.head       = ma->left->head;
        cast->head.head.kind  = AST_CAST;
        cast->head.head.flags = AST_FLAG_COMPILER_GENERATED;
        cast->expr            = ma->left;
        cast->cast_to         = primitive_type(PRIMITIVE_U64);
        cast->is_as_cast      = true;
        AstExpr *args[1] = {(AstExpr *)cast};
        AstExpr *hashed = (AstExpr *)make_prelude_call(typer, mix, args, 1, (Ast *)call);
        Type *result = check_expression(typer, hashed, NULL);
        if (!result) return NULL;
        call->head.replacement = hashed;
        return result;
    }
    if (type == NULL || type->kind != TYPE_STRUCT || is_interface_type(type)) return NULL;
    TypeStruct *struct_type = (TypeStruct *)type;
    AstStruct *node = struct_type->node;
    if (node == NULL || node->is_union) return NULL;
    if (get_struct_member(node, "hash") || get_struct_method(node, "hash")) return NULL;
    if (node->generic_struct && get_struct_method(node->generic_struct, "hash")) return NULL;
    DynamicArray members = node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        // The hash of an embedded member is the hash of the struct, as its methods are (docs/embedding.md)
        if ((member->flags & IDENTIFIER_IS_EMBEDDED) && member->type && member->type->kind == TYPE_STRUCT &&
            get_struct_method(((TypeStruct *)member->type)->node, "hash")) return NULL;
    }
    *handled = true;

    char *name = type_to_str(type);
    AstIdentifier *bad = NULL;
    if (!struct_is_comparable(struct_type, &bad)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ma->right, "Type %s has no method 'hash', and one can't be made of its members: %s is a %s", name, bad->name, type_to_str(bad->type));
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Give %s a method hash, e.g hash :: method () -> u64 { return hashCombine(..., ...); }", name);
        return NULL;
    }
    Type *operands[2] = {type, type};
    AstFunctionDefn *other = NULL;
    if (find_operator(typer, TOKEN_DOUBLE_EQUAL, operands, 2, &other)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ma->right, "Type %s has no method 'hash', and has an operator == of its own, so a hash of its members could tell equal values apart", name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Give %s a method hash that agrees with its ==", name);
        return NULL;
    }

    AstIdentifier *combine = collections_function(typer, "hashCombine");
    AstIdentifier *mix     = collections_function(typer, "hashU64");
    AstIdentifier *members_hash = collections_function(typer, "hashMembers");
    if (!combine || !mix || !members_hash) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)call, "Compiler Error: hashCombine, hashU64 and hashMembers of the prelude weren't found");
        return NULL;
    }

    // A receiver that isn't a variable, e.g points[i].hash() or f().hash(): hashMembers(x), computed once
    AstIdentifier *variable = NULL;
    if (is_literal_identifier(ma->left)) {
        AstLiteral *left = (AstLiteral *)ma->left;
        variable = left->as.value.identifier.resolved_identifier;
    }
    if (variable == NULL) {
        AstExpr *args[1] = {ma->left};
        AstFunctionCall *through = make_prelude_call(typer, members_hash, args, 1, (Ast *)call);
        Type *result = check_expression(typer, (AstExpr *)through, NULL);
        if (!result) return NULL;
        call->head.replacement = (AstExpr *)through;
        return result;
    }

    // The hash of each member, combined from the first
    AstExpr *combined = NULL;
    Type *u64_type = primitive_type(PRIMITIVE_U64);
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        if (member->flags & IDENTIFIER_IS_CONSTANT) continue;
        AstExpr *receiver = (AstExpr *)make_resolved_identifier_literal(typer, variable, (Ast *)ma->left);
        AstExpr *place = make_member_access_of(typer, receiver, member->name);
        AstExpr *hash = NULL;
        TypeKind kind = member->type->kind;
        if (kind == TYPE_INTEGER || kind == TYPE_ENUM || kind == TYPE_POINTER) {
            AstCast *cast = ast_allocate(typer->parser, sizeof(AstCast));
            cast->head.head       = ma->left->head;
            cast->head.head.kind  = AST_CAST;
            cast->head.head.flags = AST_FLAG_COMPILER_GENERATED;
            cast->expr            = place;
            cast->cast_to         = u64_type;
            cast->is_as_cast      = true;
            AstExpr *args[1] = {(AstExpr *)cast};
            hash = (AstExpr *)make_prelude_call(typer, mix, args, 1, (Ast *)call);
        } else {
            hash = (AstExpr *)generate_method_call(typer, place, "hash", NULL, 0);
        }
        if (combined == NULL) {
            combined = hash;
        } else {
            AstExpr *args[2] = {combined, hash};
            combined = (AstExpr *)make_prelude_call(typer, combine, args, 2, (Ast *)call);
        }
    }
    if (combined == NULL) {   // No members
        AstExpr *args[1] = {tree_integer(typer, 0, (Ast *)call)};
        combined = (AstExpr *)make_prelude_call(typer, mix, args, 1, (Ast *)call);
    }
    Type *result = check_expression(typer, combined, NULL);
    if (!result) return NULL;
    call->head.replacement = combined;
    return result;
}

// Rewrites E.f(...) of a @static function f of every enum, of 'extend enum E { ... }', as f<E>(...), e.g Color.from(n) is
// from<Color>(n). An enum's own value or static function of that name comes first. False after an error
static bool rewrite_enum_static_call(Typer *typer, AstFunctionCall *call) {
    AstMemberAccess *ma = (AstMemberAccess *)call->expression;
    if (!is_literal_identifier(ma->right)) return true;
    char *name = ((AstLiteral *)ma->right)->as.value.identifier.name;

    // The enum by its name, e.g Color, or with its namespace, e.g game.Color
    AstIdentifier *named = NULL;
    if (is_literal_identifier(ma->left)) {
        AstLiteral *left = (AstLiteral *)ma->left;
        named = left->as.value.identifier.resolved_identifier ? left->as.value.identifier.resolved_identifier : lookup_from_scope(typer->parser, typer->current_scope, left->as.value.identifier.name);
    } else if (ma->left->head.kind == AST_MEMBER_ACCESS) {
        bool failed = false;
        named = resolve_qualified_name(typer, ma->left, &failed);
        if (failed) return false;
    }
    if (named == NULL || !(named->flags & (IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_TYPE_ALIAS))) return true;
    if (!check_declaration_of(typer, named)) return false;
    Type *enum_type = named->type;
    if (enum_type == NULL || enum_type->kind != TYPE_ENUM) return true;
    if (find_enum_member(((TypeEnum *)enum_type)->node, name) || find_type_static(typer, enum_type, name)) return true;
    AstFunctionDefn *func = find_enum_static(typer, (TypeEnum *)enum_type, name);
    if (func == NULL) return true;
    if (func->is_enum_constant) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ma->right, "%s is a constant of every enum, so it isn't called, e.g %s.%s", name, type_to_str(enum_type), name);
        return false;
    }

    index_identifier_use((Ast *)ma->left, named);
    index_identifier_use((Ast *)ma->right, func->identifier);
    call->expression = (AstExpr *)make_resolved_identifier_literal(typer, func->identifier, (Ast *)ma);
    call->type_args  = da_init(1, sizeof(Type *));
    da_append(&call->type_args, enum_type);
    return true;
}

// Warns about the variables of the function whose value is never used, declared since 'start' in typer->function_locals. A
// variable that is only given values, e.g 'x = 5;', isn't used either. An error that is taken and never looked at gets a
// warning of its own, as it is a failure that goes unnoticed. '_' and the variables of a generic are warned about once
static void warn_unused_locals(Typer *typer, AstFunctionDefn *func, int start) {
    if (typer->indexing_unused_generics) return;
    // A statement that was skipped after a syntax error may be what uses a variable, e.g the 'return s' of 's: Store;'
    AstFile *file = func->head.head.file;
    if (file && file->has_syntax_errors && typer->parser->skipped_statements > 0) return;
    if (func->generic_function && func->generic_function->instances.count > 0 && ((AstFunctionDefn **)func->generic_function->instances.items)[0] != func) return;
    for (int i = start; i < typer->function_locals.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)typer->function_locals.items)[i];
        if (ident->is_read || !ident->name || ident->name[0] == '_' || ident->name[0] == '$') continue;
        if (ident->head.flags & AST_FLAG_COMPILER_GENERATED) continue;
        if (ident->type && is_error_type(typer, ident->type)) {
            report_error_ast(typer->parser, LABEL_WARNING, (Ast *)ident, "The error '%s' is never looked at, so a failure goes unnoticed", ident->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Check it, e.g 'if %s != null { ... }', or don't take it, so it is thrown: 'v := f();'", ident->name);
        } else {
            report_error_ast(typer->parser, LABEL_WARNING, (Ast *)ident, "'%s' is declared but its value is never used", ident->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Remove it, or name it _ when a value must be taken, e.g '_, err := f();'");
        }
    }
}

//
// Code parameters: a parameter of type ast.Code, ast.Expr<T> or e.g ast.FunctionCall takes the code of its argument instead of its value. The function is
// copied for each call and put in where it is called (AstFunctionCall.is_inline), so 'insertcode c' puts the code there
// and it runs with the names of where it was written. See TypeCode and docs/compile_time.md
//

// The text of the code as it is written, e.g "xs.count == 3": where it is in its file and its length
static const char *code_text_span(AstExpr *code, int *length) {
    AstFile *file = code->head.file;
    int start = expression_text_start(code);
    int end   = code->head.end.input_idx;
    *length = 0;
    if (!file || !file->text || end <= start) return "";
    // The closing parens of the code, which its end leaves out, e.g of !(a > 0)
    if (file->text[end] == ')') {
        int depth = 0;
        for (int i = start; i < end; i++) depth += file->text[i] == '(' ? 1 : file->text[i] == ')' ? -1 : 0;
        while (depth > 0 && file->text[end] == ')') { end++; depth--; }
    }
    *length = end - start;
    return file->text + start;
}

static char *code_text(AstExpr *code) {
    int length;
    const char *span = code_text_span(code, &length);
    char *text = malloc(length + 1);
    memcpy(text, span, length);
    text[length] = '\0';
    return text;
}

// The type parameter of the function that the type is, e.g T, or -1
static int type_parameter_index(AstFunctionDefn *func, Type *type) {
    if (type == NULL || type->kind != TYPE_NAME) return -1;
    for (int i = 0; i < func->type_params.count; i++) {
        if (strcmp(((AstIdentifier **)func->type_params.items)[i]->name, type->name) == 0) return i;
    }
    return -1;
}

// True if the type mentions a type parameter of the function, e.g ?T or []T
static bool mentions_type_parameter(AstFunctionDefn *func, Type *type) {
    for (int i = 0; i < func->type_params.count; i++) {
        if (type_mentions_name(type, ((AstIdentifier **)func->type_params.items)[i]->name)) return true;
    }
    return false;
}

// A value of the type, where one of the wanted type is, after its untyped literals got the type
static bool code_argument_fits(Typer *typer, AstExpr *arg, Type *given, Type *wanted) {
    if (wanted == NULL || given == NULL) return true;
    if (is_untyped_type(given)) return true;   // A literal, which takes the wanted type
    if (types_are_equal(given, wanted) || can_cast_implicitly(given, wanted)) return true;
    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arg, "Expected %s, but this is %s", text_bold(type_to_str(wanted)), text_bold(type_to_str(given)));
    return false;
}

// A call of a function with Code parameters: the arguments are checked here, where they are written, and the function is
// copied for the call, with the code of each Code parameter, and checked
static Type *check_code_call(Typer *typer, AstFunctionCall *call, AstFunctionDefn *generic) {
    Parser *parser = typer->parser;
    char *name = generic->identifier ? generic->identifier->name : "function";
    int count = generic->parameters.count;
    if (generic->is_variadic) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)call, "A function with Code parameters can't have a variadic parameter yet");
        return NULL;
    }
    // The arguments in the order of the parameters: by their place, then by name, and the default values of the others
    AstArgument **ordered = calloc(count > 0 ? count : 1, sizeof(AstArgument *));
    for (int i = 0; i < call->arguments.count; i++) {
        AstArgument *arg = ((AstArgument **)call->arguments.items)[i];
        int index = i;
        if (arg->ident) {
            index = -1;
            for (int k = 0; k < count; k++) {
                if (strcmp(((AstIdentifier **)generic->parameters.items)[k]->name, arg->ident->name) == 0) index = k;
            }
            if (index < 0) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)arg->ident, "'%s' has no parameter named '%s'", name, arg->ident->name);
                return NULL;
            }
        }
        if (index >= count) {
            int skip = call->is_method_call ? 1 : 0;
            report_error_ast(parser, LABEL_ERROR, (Ast *)call, "'%s' takes %d argument%s, and is given %d", name, count - skip, count - skip == 1 ? "" : "s", call->arguments.count - skip);
            if (generic->identifier) report_error_ast(parser, LABEL_NOTE, (Ast *)generic->identifier, "Here is the definition of '%s'", name);
            return NULL;
        }
        if (ordered[index]) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)arg, "'%s' is given twice", ((AstIdentifier **)generic->parameters.items)[index]->name);
            return NULL;
        }
        arg->param_index = index;
        ordered[index] = arg;
    }
    for (int k = 0; k < count; k++) {
        if (ordered[k]) continue;
        AstIdentifier *param = ((AstIdentifier **)generic->parameters.items)[k];
        AstExpr *fallback = param->decl && param->decl->values.count > 0 ? ((AstExpr **)param->decl->values.items)[0] : param->value;
        if (fallback == NULL || (param->type && param->type->kind == TYPE_CODE)) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)call, "'%s' isn't given '%s'", name, param->name);
            if (generic->identifier) report_error_ast(parser, LABEL_NOTE, (Ast *)generic->identifier, "Here is the definition of '%s'", name);
            return NULL;
        }
        AstArgument *arg = ast_allocate(parser, sizeof(AstArgument));
        arg->head.kind   = AST_ARGUMENT;
        arg->head.file   = call->head.head.file;
        arg->head.start  = call->head.head.end;
        arg->head.end    = call->head.head.end;
        arg->value       = fallback;
        arg->param_index = k;
        arg->is_default  = true;
        ordered[k] = arg;
    }
    call->arguments.count = 0;
    for (int k = 0; k < count; k++) da_append(&call->arguments, ordered[k]);
    free(ordered);

    // The type arguments: given, e.g f<int>(...), or from the arguments of an ast.Expr<T> or a T
    DynamicArray type_args = da_init(generic->type_params.count + 1, sizeof(Type *));
    for (int i = 0; i < generic->type_params.count; i++) {
        Type *given = i < call->type_args.count ? resolve_type(typer, ((Type **)call->type_args.items)[i]) : NULL;
        da_append(&type_args, given);
    }
    Type **bound = (Type **)type_args.items;

    // The arguments of a type made of type parameters, e.g the receiver of a method of a generic struct, self: *Box<T>,
    // bind them
    if (generic->type_params.count > 0 && generic->type_params.count <= 32) {
        TypeBinding given[32] = {0};
        for (int i = 0; i < count; i++) {
            AstIdentifier *param = ((AstIdentifier **)generic->parameters.items)[i];
            AstExpr *value = ((AstArgument **)call->arguments.items)[i]->value;
            Type *wanted = param->type;
            if (wanted == NULL || wanted->kind == TYPE_CODE || type_parameter_index(generic, wanted) >= 0 || !mentions_type_parameter(generic, wanted)) continue;
            if (is_unchecked_short_lambda(value)) continue;
            Type *type = check_expression(typer, value, NULL);
            if (!type) return NULL;
            if (!unify_types(typer, generic, given, wanted, type, value, param)) return NULL;
        }
        for (int k = 0; k < generic->type_params.count; k++) {
            if (bound[k] == NULL && given[k].kind == BINDING_TYPED) bound[k] = given[k].type;
        }
    }

    // The arguments of the Code parameters, and of those whose type is a type parameter, first: they bind it
    for (int i = 0; i < count; i++) {
        AstIdentifier *param = ((AstIdentifier **)generic->parameters.items)[i];
        AstExpr *value = ((AstArgument **)call->arguments.items)[i]->value;
        Type *wanted = param->type;
        if (wanted == NULL) continue;   // e.g message := "", of the type of its default value
        bool is_code = wanted->kind == TYPE_CODE;
        if (is_code) wanted = ((TypeCode *)wanted)->of;

        int index = type_parameter_index(generic, wanted);
        if (!is_code && index < 0) continue;   // After the copy is made, against its type

        Type *ctx = NULL;
        if (index >= 0) ctx = bound[index];
        else if (wanted && !mentions_type_parameter(generic, wanted)) ctx = resolve_type(typer, wanted);
        else if (wanted && wanted->kind == TYPE_FUNCTION && is_unchecked_short_lambda(value)) {
            // A lambda for an ast.Expr<(T) -> U>, e.g u => u.age > 18: the types of its parameters from the bound type
            // parameters, and its result binds more of them, like a lambda given to a generic function
            TypeBinding bindings[32] = {0};
            int n = generic->type_params.count < 32 ? generic->type_params.count : 32;
            for (int k = 0; k < n; k++) if (bound[k]) bindings[k] = (TypeBinding){ bound[k], BINDING_TYPED, (Ast *)value };
            AstIdentifier lambda_param = *param;
            lambda_param.type = wanted;
            // Its tree is read, so it is checked like an expression tree, e.g a call that gives a value and an error is
            // its value, e.g p.author() of p => p.author().name
            ((AstFunctionDefn *)value)->is_code_lambda = true;
            if (!check_short_lambda_argument(typer, generic, bindings, (AstFunctionDefn *)value, &lambda_param)) return NULL;
            for (int k = 0; k < n; k++) {
                if (bound[k] || bindings[k].kind == BINDING_NONE) continue;
                bound[k] = bindings[k].kind == BINDING_UNTYPED_FLOAT ? primitive_type(PRIMITIVE_FLOAT) : bindings[k].kind == BINDING_UNTYPED_INT ? solidify_untyped_type(bindings[k].type) : bindings[k].type;
            }
            continue;
        } else if (wanted) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)param, "The type of an expression taken as code can be a type parameter, e.g ast.Expr<T>, but not one made of it, e.g %s, unless its argument is a lambda", type_to_str(wanted));
            return NULL;
        }
        if (is_code && is_unchecked_short_lambda(value)) ((AstFunctionDefn *)value)->is_code_lambda = true;   // Its tree is read
        Type *type = check_expression(typer, value, ctx);
        if (!type) return NULL;
        if (is_code && !code_is_node(typer, value, param, name)) return NULL;
        if (index >= 0 && bound[index] == NULL) {
            if (is_untyped_type(type)) type = solidify_untyped_expr(value, type);
            bound[index] = type;
        } else if (!code_argument_fits(typer, value, type, ctx)) {
            return NULL;
        }
        if (is_code && is_untyped_type(value->type)) solidify_untyped_expr(value, value->type);
    }
    for (int i = 0; i < generic->type_params.count; i++) {
        if (bound[i]) continue;
        AstIdentifier *param = ((AstIdentifier **)generic->type_params.items)[i];
        report_error_ast(parser, LABEL_ERROR, (Ast *)call, "The type of '%s' of '%s' isn't known from the arguments", param->name, name);
        report_error_ast(parser, LABEL_HINT, NULL, "Give it, e.g %s<int>(...)", name);
        return NULL;
    }

    // The copy for this call, with the type parameters bound
    AstBlock *scope    = ast_allocate(parser, sizeof(AstBlock));
    scope->head        = generic->body->head;
    scope->kind        = BLOCK_IMPERATIVE;
    scope->parent      = generic->body->parent;
    scope->statements  = da_init(1, sizeof(Ast *));
    scope->identifiers = da_init(type_args.count + 1, sizeof(AstIdentifier *));
    scope->enclosing_function = generic->body->parent ? generic->body->parent->enclosing_function : NULL;
    for (int i = 0; i < generic->type_params.count; i++) {
        AstIdentifier *b = ast_allocate(parser, sizeof(AstIdentifier));
        memcpy(b, ((AstIdentifier **)generic->type_params.items)[i], sizeof(AstIdentifier));
        b->type   = bound[i];
        b->scope  = scope;
        b->flags |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_TYPE_ALIAS;
        da_append(&scope->identifiers, b);
    }
    if (typer->generic_depth >= GENERIC_DEPTH_LIMIT) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)call, "Too many nested copies of functions with Code parameters (the limit is %d), in '%s'", GENERIC_DEPTH_LIMIT, name);
        return NULL;
    }
    AstFunctionDefn *instance = reparse_generic_function(parser, generic, scope);
    if (!instance) return NULL;
    AstIdentifier *ident = ast_allocate(parser, sizeof(AstIdentifier));
    memcpy(ident, generic->identifier, sizeof(AstIdentifier));
    instance->identifier       = ident;
    instance->is_lambda        = false;
    instance->is_method        = false;
    instance->generic_function = generic;
    instance->type_args        = type_args;
    instance->instance_name    = name;
    instance->instance_key     = "";
    for (int i = 0; i < count; i++) {
        AstIdentifier *param = ((AstIdentifier **)instance->parameters.items)[i];
        AstExpr *value = ((AstArgument **)call->arguments.items)[i]->value;
        if (param->type == NULL || param->type->kind != TYPE_CODE) continue;
        param->code       = value;
        param->code_scope = typer->current_scope;
        param->code_file  = typer->current_file;
        param->code_function = typer->enclosing_function;
    }

    Typer saved_state = *typer;
    typer->current_file        = generic->head.head.file;
    typer->current_scope       = scope;
    typer->enclosing_loop      = NULL;
    typer->inside_declaration  = NULL;
    typer->array_literal_depth = 0;
    typer->generic_depth      += 1;
    typer->runtime_branch_depth = 0;
    typer->code_call          = call;
    typer->code_call_reported = false;
    typer->enclosing_function_stack = da_init(2, sizeof(AstFunctionDefn *));
    Type *ok = check_function_defn(typer, instance);
    bool reported = typer->code_call_reported;
    typer_restore_state(typer, saved_state);
    typer->inside_declaration   = saved_state.inside_declaration;
    typer->generic_depth        = saved_state.generic_depth;
    typer->runtime_branch_depth = saved_state.runtime_branch_depth;
    typer->code_call            = saved_state.code_call;
    typer->code_call_reported   = saved_state.code_call_reported;
    if (!ok) {
        if (!reported) report_error_ast(parser, LABEL_NOTE, (Ast *)call, "... in '%s', put in here", name);
        return NULL;
    }
    ident->type = instance->head.type;

    // The other arguments, against the types of the copy's parameters
    for (int i = 0; i < count; i++) {
        AstIdentifier *param = ((AstIdentifier **)instance->parameters.items)[i];
        AstExpr **value = &((AstArgument **)call->arguments.items)[i]->value;
        if (param->type->kind == TYPE_CODE || (*value)->type) continue;
        Type *type = check_expression(typer, *value, param->type);
        if (!type) return NULL;
        if (param->type->kind == TYPE_ANY && type->kind != TYPE_ANY) {
            *value = (AstExpr *)generate_cast_to_any(typer, *value);
            continue;
        }
        if (!code_argument_fits(typer, *value, type, param->type)) return NULL;
    }

    bool in_tree = typer->enclosing_function && typer->enclosing_function->is_code_lambda;
    if (instance->return_types.count > 1 && !in_tree) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)call, "A function with Code parameters gives one value for now, and '%s' gives %d", name, instance->return_types.count);
        return NULL;
    }
    Type *result = instance->return_types.count == 1 ? ((Type **)instance->return_types.items)[0] : primitive_type(PRIMITIVE_VOID);
    if (instance->return_types.count > 1) {   // In a lambda that is read as a tree, e.g a.posts().sum(p => p.views)
        TypeTuple *tuple = type_alloc(&parser->type_table, sizeof(TypeTuple));
        tuple->head.kind = TYPE_TUPLE;
        tuple->types     = da_init(instance->return_types.count, sizeof(Type *));
        for (int i = 0; i < instance->return_types.count; i++) da_append(&tuple->types, ((Type **)instance->return_types.items)[i]);
        result = (Type *)tuple;
        mark_runs_only_as_tree(typer);
    }
    call->func_defn = instance;
    call->is_inline = true;
    call->expression->type = instance->head.type;
    call->head.type = result;
    call->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    return result;
}

// insertcode c of a Code parameter c: its code, which was checked where it was written. Gives NULL when the text isn't a
// Code parameter, and sets *handled
// A call of one of the functions of std/prelude/ast.sd that make the nodes of a Code e.g codeBinary(text, "+", left, right)
static AstExpr *code_call(Typer *typer, char *name, AstExpr **args, int count, Ast *at) {
    Parser *parser = typer->parser;
    AstIdentifier *function = lookup_from_scope(parser, parser->ast_file->scope, name);
    if (function == NULL) {
        report_error_ast(parser, LABEL_ERROR, at, "Compiler Error: '%s' isn't in std/prelude/ast.sd", name);
        return NULL;
    }
    AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
    call->head.head       = *at;
    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    call->expression      = (AstExpr *)make_resolved_identifier_literal(typer, function, at);
    call->arguments       = da_init(count > 0 ? count : 1, sizeof(AstArgument *));
    call->type_args       = da_init(1, sizeof(Type *));
    call->paren_start_token.start = at->start;
    call->paren_start_token.end   = at->start;
    for (int i = 0; i < count; i++) {
        AstArgument *arg = generate_argument_from_expr(typer, args[i]);
        da_append(&call->arguments, arg);
    }
    return (AstExpr *)call;
}

static AstExpr *tree_of(Typer *typer, AstFunctionDefn *copy, AstExpr *b, AstExpr *a);

// The ast.Function (a lambda) of a short lambda in code, e.g u => u.age >= minAge. It is made like an expression tree: the parts
// that don't use its parameters are values, made where the code was written (the current scope)
static AstExpr *code_lambda_of(Typer *typer, AstFunctionDefn *lambda, Ast *at) {
    Parser *parser = typer->parser;
    Ast *checked = lambda->body && lambda->body->statements.count == 1 ? ((Ast **)lambda->body->statements.items)[0] : NULL;
    if (checked == NULL || checked->kind != AST_RETURN || ((AstReturn *)checked)->values.count != 1) {
        AstExpr *text = tree_string(typer, code_text((AstExpr *)lambda), at);
        return code_call(typer, "astExpr", &text, 1, at);
    }
    AstExpr *a = ((AstExpr **)((AstReturn *)checked)->values.items)[0];
    AstFunctionDefn *copy = reparse_short_lambda(parser, lambda, typer->current_scope);
    if (copy == NULL) return NULL;
    AstExpr *b = ((AstExpr **)((AstReturn *)((Ast **)copy->body->statements.items)[0])->values.items)[0];

    AstExpr *body = tree_of(typer, copy, b, a);
    if (!body) return NULL;

    AstExpr *node = NULL;
    for (int i = 0; i < copy->parameters.count; i++) {
        AstExpr *name = tree_string(typer, ((AstIdentifier **)copy->parameters.items)[i]->name, at);
        if (i == 0) {
            AstExpr *args[2] = { name, body };
            node = code_call(typer, "astTreeLambda", args, 2, at);
        } else {
            AstExpr *args[2] = { node, name };
            node = code_call(typer, "astTreeLambdaParameter", args, 2, at);
        }
        if (!node) return NULL;
    }
    if (node == NULL) {   // () => expr
        AstExpr *args[2] = { tree_string(typer, "", at), body };
        node = code_call(typer, "astTreeLambda", args, 2, at);
        if (!node) return NULL;
    }
    for (int i = 0; i < lambda->captures.count; i++) {   // The locals of the functions around it that it uses
        AstExpr *add[2] = { node, tree_string(typer, ((AstIdentifier **)lambda->captures.items)[i]->name, at) };
        node = code_call(typer, "astCapture", add, 2, at);
        if (!node) return NULL;
    }
    AstExpr *args[2] = { node, tree_string(typer, code_text((AstExpr *)lambda), at) };
    return code_call(typer, "astText", args, 2, at);
}

// The kinds of trees, as AstKind of std/prelude/ast.sd names them, and the struct of each
enum {
    TK_IDENTIFIER, TK_INT, TK_FLOAT, TK_STRING, TK_CHAR, TK_BOOL, TK_NULL, TK_ENUM_VALUE, TK_BINARY, TK_UNARY, TK_MEMBER,
    TK_INDEX, TK_CALL, TK_CAST, TK_RANGE, TK_IF_EXPR, TK_SWITCH_EXPR, TK_FUNCTION, TK_STRUCT_LITERAL, TK_ARRAY_LITERAL,
    TK_MAP_LITERAL, TK_SIZEOF, TK_TYPE_VALUE, TK_DEFAULT, TK_EVAL, TK_INSERT, TK_VALUE, TK_EXPR, TK_BLOCK, TK_STATEMENT,
    TK_SWITCH_ARM, TK_PARAMETER, TK_TYPE_PARAMETER, TK_ATTRIBUTE, TK_TYPE_EXPR, TK_COUNT
};

static const char *tree_kind_names[TK_COUNT] = {
    "identifier", "int", "float", "string", "char", "bool", "null", "enumValue", "binary", "unary", "member",
    "index", "call", "cast", "range", "ifExpr", "switchExpr", "function", "structLiteral", "arrayLiteral",
    "mapLiteral", "sizeof", "typeValue", "default", "eval", "insertExpr", "value", "otherExpr", "block", "otherStatement",
    "switchArm", "parameter", "typeParameter", "attribute", "typeExpr",
};

static const char *tree_struct_names[TK_COUNT] = {
    "Identifier", "IntLiteral", "FloatLiteral", "StringLiteral", "CharLiteral", "BoolLiteral", "Literal", "EnumLiteral",
    "BinaryExpr", "UnaryExpr", "MemberExpr", "IndexExpr", "FunctionCall", "CastExpr", "RangeExpr", "IfExpr", "SwitchExpr",
    "Function", "StructLiteral", "ArrayLiteral", "MapLiteral", "SizeofExpr", "TypeValue", "DefaultExpr", "EvalExpr",
    "InsertExpr", "Value", "Expr", "Block", "OtherStatement", "SwitchArm", "Parameter", "TypeParameter", "Attribute", "TypeExpr",
};

static AstExpr *tree_float(Typer *typer, double value, Ast *at) {
    AstLiteral *literal = ast_allocate(typer->parser, sizeof(AstLiteral));
    literal->head.head       = *at;
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->kind            = LITERAL_FLOAT;
    literal->as.value.floating = value;
    return (AstExpr *)literal;
}

// The base of an integer as it is written, e.g 16 of 0xFF
static int integer_base(AstExpr *expr) {
    int length;
    const char *text = code_text_span(expr, &length);
    if (length > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) return 16;
    if (length > 2 && text[0] == '0' && (text[1] == 'b' || text[1] == 'B')) return 2;
    if (length > 2 && text[0] == '0' && (text[1] == 'o' || text[1] == 'O')) return 8;
    return 10;
}

// A type as it is written: the type, and where it is written in its file. A type that isn't found in the file has no
// file, and its text is its name, e.g of a type that was inferred
typedef struct WrittenType { Type *type; AstFile *file; Pos start, end; } WrittenType;

// The position of the index of the text, from a position before it
static Pos pos_after(AstFile *file, Pos from, int to) {
    Pos at = from;
    for (int i = from.input_idx; i < to && file->text[i]; i++) {
        if (file->text[i] == '\n') { at.line++; at.col = 1; } else at.col++;
    }
    at.input_idx = to;
    return at;
}

// The type, written from start up to end in the file, without the spaces around it. ref is a position before start
static WrittenType written_at(Type *type, AstFile *file, Pos ref, int start, int end) {
    WrittenType written = { type, NULL, {0}, {0} };
    if (!file || !file->text || start < ref.input_idx || end <= start) return written;
    while (start < end && isspace((unsigned char)file->text[start])) start++;
    while (end > start && isspace((unsigned char)file->text[end - 1])) end--;
    if (end <= start) return written;
    written.file  = file;
    written.start = pos_after(file, ref, start);
    written.end   = pos_after(file, written.start, end);
    return written;
}

// The index of the bracket that closes the one at open, e.g the ) of (, or -1
static int closing_bracket(const char *text, int open, int end) {
    int depth = 0;
    for (int i = open; i < end && text[i]; i++) {
        char c = text[i];
        if (c == '"' || c == '\'') {   // A string or a char, whose brackets don't count
            for (i++; i < end && text[i] && text[i] != c; i++) if (text[i] == '\\') i++;
            continue;
        }
        if (c == '(' || c == '[' || c == '{' || c == '<') depth++;
        else if (c == ')' || c == ']' || c == '}' || (c == '>' && text[i - 1] != '-')) { if (--depth == 0) return i; }
    }
    return -1;
}

// The types of a list as they are written, e.g (int, string) of -> (int, string) or <f64, int> of max<f64, int>: count
// of them, split at the commas that are in no brackets. Each has no file when the text isn't count types
static void written_list(WrittenType *out, Type **types, int count, AstFile *file, Pos ref, int start, int end) {
    for (int i = 0; i < count; i++) out[i] = (WrittenType){ types[i], NULL, {0}, {0} };
    if (!file || !file->text || count == 0) return;
    const char *text = file->text;
    while (start < end && isspace((unsigned char)text[start])) start++;
    while (end > start && isspace((unsigned char)text[end - 1])) end--;
    if (end > start && (text[start] == '(' || text[start] == '<') && closing_bracket(text, start, end) == end - 1) { start++; end--; }
    int pieces = 0, piece_start = start, depth = 0;
    for (int i = start; i <= end; i++) {
        char c = i < end ? text[i] : ',';
        if (c == '(' || c == '[' || c == '{' || c == '<') depth++;
        else if (c == ')' || c == ']' || c == '}' || (c == '>' && text[i - 1] != '-')) depth--;
        else if (c == ',' && depth == 0) {
            if (pieces < count) out[pieces] = written_at(types[pieces], file, ref, piece_start, i);
            pieces++;
            piece_start = i + 1;
        }
    }
    if (pieces != count) for (int i = 0; i < count; i++) out[i].file = NULL;
}

static bool is_word_at(const char *text, int at, const char *word) {
    int length = strlen(word);
    bool before = at == 0 || !(isalnum((unsigned char)text[at - 1]) || text[at - 1] == '_');
    bool after  = !(isalnum((unsigned char)text[at + length]) || text[at + length] == '_');
    return before && after && strncmp(text + at, word, length) == 0;
}

// The type of a cast, e.g f64 of x as f64
static WrittenType written_cast_type(AstCast *cast) {
    AstFile *file = cast->head.head.file;
    WrittenType none = { cast->cast_to, NULL, {0}, {0} };
    if (!file || !file->text || !cast->expr || cast->head.head.flags & AST_FLAG_COMPILER_GENERATED) return none;
    int end = cast->head.head.end.input_idx;
    for (int i = cast->expr->head.end.input_idx; i + 2 < end; i++) {
        if (is_word_at(file->text, i, "as")) return written_at(cast->cast_to, file, cast->head.head.start, i + 2, end);
    }
    return none;
}

// The type a struct literal is written with, e.g Point of Point{1, 2}
static WrittenType written_literal_type(AstStructLiteral *literal) {
    AstFile *file = literal->head.head.file;
    WrittenType none = { literal->explicit_type, NULL, {0}, {0} };
    if (!file || !file->text) return none;
    int start = literal->head.head.start.input_idx, end = literal->head.head.end.input_idx;
    for (int i = start; i < end; i++) if (file->text[i] == '{') return written_at(literal->explicit_type, file, literal->head.head.start, start, i);
    return none;
}

// The type in the parens of sizeof(T), or the whole of a type value, e.g User of t := User
static WrittenType written_type_of(AstExpr *expr, Type *type) {
    AstFile *file = expr->head.file;
    WrittenType none = { type, NULL, {0}, {0} };
    if (!file || !file->text) return none;
    int start = expr->head.start.input_idx, end = expr->head.end.input_idx;
    if (expr->head.kind == AST_SIZEOF) {
        for (int i = start; i < end; i++) {
            if (file->text[i] != '(') continue;
            int close = closing_bracket(file->text, i, end + 1);
            return close < 0 ? none : written_at(type, file, expr->head.start, i + 1, close);
        }
        return none;
    }
    return written_at(type, file, expr->head.start, start, end);
}

// The type of a parameter, e.g int of n: int or n: int = 0, after its ':'. None for one of the type of its default, e.g
// format := ""
static WrittenType written_parameter_type(AstIdentifier *param) {
    WrittenType none = { param->type, NULL, {0}, {0} };
    AstDeclaration *decl = param->decl;
    AstFile *file = decl ? decl->head.file : NULL;
    if (!file || !file->text) return none;
    const char *text = file->text;
    int start = decl->head.start.input_idx, end = decl->head.end.input_idx;
    int colon = -1, depth = 0;
    for (int i = start; i < end; i++) {
        if (text[i] == ':' && depth == 0) { colon = i; break; }
        if (text[i] == '(') depth++; else if (text[i] == ')') depth--;
    }
    if (colon < 0) return none;
    int type_start = colon + 1;
    while (type_start < end && isspace((unsigned char)text[type_start])) type_start++;
    if (type_start >= end || text[type_start] == '=' || text[type_start] == ':') return none;
    int type_end = end;
    depth = 0;
    for (int i = type_start; i < end; i++) {
        char c = text[i];
        if (c == '(' || c == '[' || c == '{' || c == '<') depth++;
        else if (c == ')' || c == ']' || c == '}' || (c == '>' && text[i - 1] != '-')) depth--;
        else if (c == '=' && depth == 0 && text[i + 1] != '=' && text[i + 1] != '>') { type_end = i; break; }
    }
    return written_at(param->type, file, decl->head.start, type_start, type_end);
}

// The results of a function as they are written, e.g int and string of -> (int, string)
static void written_results(AstFunctionDefn *func, WrittenType *out, int count) {
    AstFile *file = func->head.head.file;
    Type **types = (Type **)func->return_types.items;
    written_list(out, types, count, NULL, func->head.head.start, 0, 0);
    if (!file || !file->text || func->paren_start_token.type != '(') return;
    int open = func->paren_start_token.start.input_idx;
    int end  = func->body ? func->body->head.start.input_idx : func->head.head.end.input_idx;
    int close = closing_bracket(file->text, open, end);
    if (close < 0) return;
    for (int i = close + 1; i + 1 < end; i++) {
        if (isspace((unsigned char)file->text[i])) continue;
        if (file->text[i] == '-' && file->text[i + 1] == '>') written_list(out, types, count, file, func->paren_start_token.start, i + 2, end);
        return;
    }
}

// The type arguments of a call as they are written, e.g f64 of max<f64>(a, b)
static void written_type_args(AstFunctionCall *call, WrittenType *out, int count) {
    AstFile *file = call->head.head.file;
    Type **types = (Type **)call->type_args.items;
    written_list(out, types, count, NULL, call->head.head.start, 0, 0);
    if (!file || !file->text || !call->expression || call->paren_start_token.type != '(') return;
    int start = call->expression->head.end.input_idx, end = call->paren_start_token.start.input_idx;
    if (start >= end) return;
    written_list(out, types, count, file, call->expression->head.start, start, end);
}

// The type a method is a method of, e.g *Point of method (p: *Point), the type of its first parameter
static WrittenType written_receiver_type(AstFunctionDefn *func) {
    AstIdentifier *self = ((AstIdentifier **)func->parameters.items)[0];
    WrittenType written = written_parameter_type(self);
    written.type = self->type;
    return written;
}

// A type that has a *Type of the program: not one only the compiler has, e.g the ast.Code of a parameter
static bool is_type_of_program(Type *type) {
    if (!type || is_untyped_type(type)) return false;
    if (type->kind == TYPE_TUPLE || type->kind == TYPE_CODE || type->kind == TYPE_NAME || type->kind == TYPE_VOID || type->kind == TYPE_FUNCTION) return false;
    // A fixed array of a literal, e.g [1, 2, 3], has no capacity to check again
    return !(type->kind == TYPE_ARRAY && ((TypeArray *)type)->array_kind == ARRAY_FIXED && ((TypeArray *)type)->capacity_expr == NULL);
}

// The text of a written type: from its file, or else its name
static char *written_text(WrittenType written) {
    if (!written.file) return written.type ? (char *)type_to_str(written.type) : "";
    int length = written.end.input_idx - written.start.input_idx;
    char *text = malloc(length + 1);
    memcpy(text, written.file->text + written.start.input_idx, length);
    text[length] = 0;
    return text;
}

// Its value is known while compiling, e.g 2 * 3, sizeof(int) or a constant
static bool code_is_known(AstExpr *expr) {
    expr = code_unwrap(expr);
    if (is_constant_value(expr)) return true;
    switch (tree_kind_of(expr)) {
    case TK_SIZEOF: case TK_TYPE_VALUE: return true;
    case TK_BINARY: return code_is_known(((AstBinary *)expr)->left) && code_is_known(((AstBinary *)expr)->right);
    case TK_UNARY: {
        AstUnary *unary = (AstUnary *)expr;
        bool math = unary->operator == OP_NOT || unary->operator == OP_UNARY_MINUS || unary->operator == OP_BITWISE_NOT;
        return math && code_is_known(unary->expr);
    }
    default: return false;
    }
}

// It can be assigned to and have its address taken, e.g x, p.name, xs[i] or *p
static bool code_is_place(AstExpr *expr) {
    expr = code_unwrap(expr);
    switch (tree_kind_of(expr)) {
    case TK_IDENTIFIER: {
        AstIdentifier *ident = ((AstLiteral *)expr)->as.value.identifier.resolved_identifier;
        IdentifierFlags not_variables = IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN | IDENTIFIER_IS_NAME_OF_FUNCTION |
                                        IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_TYPE_ALIAS | IDENTIFIER_IS_NAMESPACE;
        return ident && !(ident->flags & not_variables) && ident->type && ident->type->kind != TYPE_CODE;
    }
    case TK_MEMBER: return ((AstMemberAccess *)expr)->access_kind == MEMBER_ACCESS_STRUCT_MEMBER;
    case TK_INDEX:  return true;
    case TK_UNARY:  return ((AstUnary *)expr)->operator == OP_POINTER_DEREFERENCE;
    default:        return false;
    }
}

// Made by the compiler, or by an insertcode, whose code is in build/generated.sd
static bool code_is_generated(Ast *ast) {
    return (ast->flags & AST_FLAG_COMPILER_GENERATED) || (ast->file && ast->file->generated_for);
}

// The function as it is declared: a generic one of an instance or of the copy of a function with Code parameters
static AstFunctionDefn *declared_function(AstFunctionDefn *func) {
    return func->generic_function ? func->generic_function : func;
}

// The default value of a parameter, or NULL
static AstExpr *parameter_default(AstIdentifier *param) {
    AstExpr *written = param->decl && param->decl->values.count > 0 ? ((AstExpr **)param->decl->values.items)[0] : NULL;
    if (written && written->type) return written;
    return param->value ? param->value : written;   // The one that was checked, of a copy of the declaration
}

// The name of an attribute, e.g json.Field, from its value
static const char *attribute_name(AstStructLiteral *value) {
    return value->head.type ? type_to_str(value->head.type) : "";
}

// The name of an argument of an attribute, or empty
static const char *initializer_name(AstStructInitializer *init) {
    return init->designator ? init->designator->name : init->member ? init->member->name : "";
}

static AstExpr *code_node_of(Typer *typer, AstExpr *expr, Ast *at);

// The node of a part, or of null when there is none
static AstExpr *code_node_or_null(Typer *typer, AstExpr *expr, Ast *at) {
    return expr ? code_node_of(typer, expr, at) : tree_null(typer, at);
}

// The *ast.File of a file, or null
static AstExpr *code_file_of(Typer *typer, AstFile *file, Ast *at) {
    if (!file) return tree_null(typer, at);
    AstFile *of = file->generated_for ? file->generated_for : file;
    char *ns = of->ns && of->ns->name ? of->ns->name : "";
    AstExpr *args[4] = { tree_string(typer, file->absolute_path ? file->absolute_path : "", at), tree_string(typer, ns, at),
                         tree_bool(typer, file->generated_for != NULL, at), tree_bool(typer, is_std_file(of), at) };
    return code_call(typer, "astFile", args, 4, at);
}

// The *ast.TypeExpr of a written type: its text, its Type and where it is
static AstExpr *code_type_expr(Typer *typer, WrittenType written, Ast *at) {
    AstExpr *text = tree_string(typer, written_text(written), at);
    AstExpr *node = code_call(typer, "astTypeExpr", &text, 1, at);
    if (node && is_type_of_program(written.type)) {
        node = code_call(typer, "astTypeTyped", &node, 1, at);
        if (!node) return NULL;
        da_append(&((AstFunctionCall *)node)->type_args, written.type);
    }
    if (node && written.file) {
        AstExpr *file = code_file_of(typer, written.file, at);
        if (!file) return NULL;
        Pos start = written.start, end = written.end;
        AstExpr *where[8] = { node, file, tree_integer(typer, start.line, at), tree_integer(typer, start.col, at), tree_integer(typer, start.input_idx, at),
                              tree_integer(typer, end.line, at), tree_integer(typer, end.col, at), tree_integer(typer, end.input_idx, at) };
        node = code_call(typer, "astTypeAt", where, 8, at);
    }
    return node;
}

// The *ast.Function of the function a call calls, without its body: its name, parameters, type parameters and attributes.
// The defaults of its parameters are left out of the functions that they call, so it ends
static AstExpr *code_function_header(Typer *typer, AstFunctionDefn *func, Ast *at) {
    static int depth;
    AstFunctionDefn *declared = declared_function(func);
    char *name = declared->identifier ? declared->identifier->name : "";
    AstExpr *args[6] = { tree_string(typer, name, at), tree_string(typer, name, at), tree_bool(typer, false, at), tree_bool(typer, false, at),
                         tree_bool(typer, declared->is_method, at), tree_bool(typer, declared->is_extern, at) };
    AstExpr *node = code_call(typer, "astFunction", args, 6, at);
    for (int i = 0; node && i < declared->type_params.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)declared->type_params.items)[i];
        AstExpr *add[3] = { node, tree_string(typer, param->name, at), tree_string(typer, param->name, at) };
        node = code_call(typer, "astTypeParameter", add, 3, at);
    }
    // The parameters of the function that was checked, e.g of an instance, whose defaults have types
    for (int i = 0; node && i < func->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func->parameters.items)[i];
        AstExpr *fallback = parameter_default(param);
        AstExpr *value = NULL;
        if (fallback && fallback->type && depth == 0) {
            depth++;
            value = code_node_of(typer, fallback, at);
            depth--;
            if (!value) return NULL;
        }
        bool variadic = func->is_variadic && i == func->variadic_parameter_index;
        WrittenType written = written_parameter_type(param);
        AstExpr *declared = written.file ? code_type_expr(typer, written, at) : tree_null(typer, at);
        if (!declared) return NULL;
        AstExpr *add[7] = { node, tree_string(typer, param->name, at), tree_string(typer, param->name, at), declared, value ? value : tree_null(typer, at),
                            tree_bool(typer, variadic, at), tree_bool(typer, param->type && param->type->kind == TYPE_CODE, at) };
        node = code_call(typer, "astParameter", add, 7, at);
    }
    int result_count = func->return_types.count;
    WrittenType *results = result_count > 0 ? malloc(result_count * sizeof(WrittenType)) : NULL;
    if (results) written_results(func, results, result_count);
    for (int i = 0; node && i < result_count; i++) {
        AstExpr *result = code_type_expr(typer, results[i], at);
        if (!result) { free(results); return NULL; }
        AstExpr *add[2] = { node, result };
        node = code_call(typer, "astResult", add, 2, at);
    }
    free(results);
    if (node && declared->is_method && func->parameters.count > 0) {
        AstExpr *receiver = code_type_expr(typer, written_receiver_type(func), at);
        if (!receiver) return NULL;
        AstExpr *add[2] = { node, receiver };
        node = code_call(typer, "astReceiverType", add, 2, at);
    }
    DynamicArray *attributes = declared->identifier ? &declared->identifier->attributes : NULL;
    for (int i = 0; node && attributes && i < attributes->count; i++) {
        AstStructLiteral *value = ((AstStructLiteral **)attributes->items)[i];
        const char *attribute = attribute_name(value);
        AstExpr *add[3] = { node, tree_string(typer, (char *)attribute, at), tree_string(typer, (char *)attribute, at) };
        node = code_call(typer, "astAttribute", add, 3, at);
        for (int j = 0; node && j < value->initializers.count; j++) {
            AstStructInitializer *init = ((AstStructInitializer **)value->initializers.items)[j];
            AstExpr *arg = code_node_of(typer, init->value, at);
            if (!arg) return NULL;
            AstExpr *more[3] = { node, tree_string(typer, (char *)initializer_name(init), at), arg };
            node = code_call(typer, "astAttributeArgument", more, 3, at);
        }
    }
    return node;
}

// The calls that make the *ast.Expr of an expression that was checked
static AstExpr *code_node_of(Typer *typer, AstExpr *expr, Ast *at) {
    // A conversion the compiler put in, e.g to the any of a variadic parameter, isn't in the code
    expr = code_unwrap(expr);
    AstExpr *text = tree_string(typer, code_text(expr), at);
    AstExpr *node = NULL;
#define CALL(name, ...) do { AstExpr *args_[] = { __VA_ARGS__ }; node = code_call(typer, name, args_, (int)(sizeof(args_) / sizeof(args_[0])), at); } while (0)
#define PART(var, e) AstExpr *var = code_node_or_null(typer, (e), at); if (!var) return NULL
    switch (tree_kind_of(expr)) {
    case TK_IDENTIFIER: CALL("astIdentifier", text, tree_string(typer, ((AstLiteral *)expr)->as.value.identifier.name, at)); break;
    case TK_INT:        CALL("astInt", text, tree_integer(typer, ((AstLiteral *)expr)->as.value.integer, at), tree_integer(typer, integer_base(expr), at)); break;
    case TK_FLOAT:      CALL("astFloat", text, tree_float(typer, ((AstLiteral *)expr)->as.value.floating, at)); break;
    case TK_STRING:     CALL("astString", text, tree_string(typer, ((AstLiteral *)expr)->as.value.string.data, at)); break;
    case TK_CHAR:       CALL("astChar", text, tree_integer(typer, ((AstLiteral *)expr)->as.value.integer, at)); break;
    case TK_BOOL:       CALL("astBool", text, tree_bool(typer, ((AstLiteral *)expr)->as.value.boolean, at)); break;
    case TK_NULL:       CALL("astNull", text); break;
    case TK_ENUM_VALUE: CALL("astEnumValue", text, tree_string(typer, ((AstEnumLiteral *)expr)->identifier->name, at)); break;
    case TK_UNARY: {
        AstUnary *unary = (AstUnary *)expr;
        PART(operand, unary->expr);
        CALL("astUnary", text, tree_enum_value(typer, tree_unary_operator(unary), at), operand);
        break;
    }
    case TK_BINARY: {
        AstBinary *binary = (AstBinary *)expr;
        PART(left, binary->left);
        PART(right, binary->right);
        CALL("astBinary", text, tree_enum_value(typer, tree_operator(binary->operator), at), left, right);
        break;
    }
    case TK_MEMBER: {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        PART(object, ma->left);
        bool optional = ma->flags & MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN;
        CALL("astMember", text, object, tree_string(typer, ((AstLiteral *)ma->right)->as.value.identifier.name, at), tree_bool(typer, optional, at));
        break;
    }
    case TK_INDEX: {
        AstArrayAccess *access = (AstArrayAccess *)expr;
        PART(object, access->left);
        PART(index, access->index_expr);
        CALL("astIndex", text, object, index);
        break;
    }
    case TK_CALL: {
        AstFunctionCall *call = (AstFunctionCall *)expr;
        PART(callee, call->expression);
        bool throws = expr->head.flags & AST_FLAG_THROWS_ON_ERROR;
        CALL("astCall", text, callee, tree_string(typer, code_variadic_name(call), at), tree_bool(typer, call->is_method_call, at), tree_bool(typer, throws, at));
        // The arguments as written: a method call that was checked has its receiver as its first argument, which is the
        // object of the callee
        for (int i = 0; node && i < code_argument_count(call); i++) {
            AstArgument *written = code_argument(call, i);
            PART(arg, written->value);
            AstExpr *add[4] = { node, arg, tree_string(typer, code_argument_name(call, written), at), tree_bool(typer, written->ident != NULL, at) };
            node = code_call(typer, "astArgument", add, 4, at);
        }
        int type_arg_count = call->type_args.count;   // As written, e.g f64 of max<f64>(a, b)
        WrittenType *type_args = type_arg_count > 0 ? malloc(type_arg_count * sizeof(WrittenType)) : NULL;
        if (type_args) written_type_args(call, type_args, type_arg_count);
        for (int i = 0; node && i < type_arg_count; i++) {
            AstExpr *type_arg = code_type_expr(typer, type_args[i], at);
            if (!type_arg) { free(type_args); return NULL; }
            AstExpr *add[2] = { node, type_arg };
            node = code_call(typer, "astTypeArgument", add, 2, at);
        }
        free(type_args);
        // The function it calls, without its body
        if (node && call->func_defn && !call->is_lambda_call && !call->func_defn->is_lambda) {
            AstExpr *function = code_function_header(typer, call->func_defn, at);
            if (!function) return NULL;
            AstExpr *add[2] = { node, function };
            node = code_call(typer, "astCallee", add, 2, at);
        }
        break;
    }
    case TK_CAST: {
        AstCast *cast = (AstCast *)expr;
        PART(value, cast->expr);
        AstExpr *to = code_type_expr(typer, written_cast_type(cast), at);
        if (!to) return NULL;
        CALL("astCast", text, value, tree_bool(typer, cast->with_ok, at), to);
        break;
    }
    case TK_RANGE: {
        AstRangeExpr *range = (AstRangeExpr *)expr;
        PART(start, range->start);
        PART(end, range->end);
        CALL("astRange", text, start, end, tree_bool(typer, range->inclusive, at));
        break;
    }
    case TK_IF_EXPR: {
        PART(condition, code_child(expr, "condition"));
        PART(then, code_child(expr, "then"));
        PART(otherwise, code_child(expr, "else"));
        CALL("astIfExpr", text, condition, then, otherwise);
        break;
    }
    case TK_SWITCH_EXPR: {
        AstSwitch *sw = (AstSwitch *)expr;
        PART(subject, sw->subject);
        CALL("astSwitchExpr", text, subject, tree_bool(typer, sw->is_exhaustive, at));
        for (int i = 0; node && i < sw->cases.count; i++) {
            AstCase *ast_case = ((AstCase **)sw->cases.items)[i];
            PART(value, case_arm_value(ast_case));
            AstExpr *arm[4] = { node, tree_string(typer, code_text((AstExpr *)ast_case), at), tree_bool(typer, ast_case->is_else, at), value };
            node = code_call(typer, "astArm", arm, 4, at);
            for (int j = 0; node && j < ast_case->values.count; j++) {
                PART(match, ((AstExpr **)ast_case->values.items)[j]);
                AstExpr *add[2] = { node, match };
                node = code_call(typer, "astArmValue", add, 2, at);
            }
        }
        break;
    }
    case TK_FUNCTION:
        if (short_lambda_body((AstFunctionDefn *)expr)) return code_lambda_of(typer, (AstFunctionDefn *)expr, at);
        break;
    case TK_STRUCT_LITERAL: {
        AstStructLiteral *literal = (AstStructLiteral *)expr;
        AstExpr *written = literal->explicit_type ? code_type_expr(typer, written_literal_type(literal), at) : tree_null(typer, at);
        if (!written) return NULL;
        CALL("astStructLiteral", text, written);
        for (int i = 0; node && i < literal->initializers.count; i++) {
            AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[i];
            char *name = init->designator ? init->designator->name : init->member ? init->member->name : "";
            PART(value, init->value);
            AstExpr *add[3] = { node, tree_string(typer, name, at), value };
            node = code_call(typer, "astTreeArgument", add, 3, at);
        }
        break;
    }
    case TK_ARRAY_LITERAL:
    case TK_MAP_LITERAL: {
        AstArrayLiteral *literal = (AstArrayLiteral *)expr;
        CALL(literal->is_map_literal ? "astMapLiteral" : "astArrayLiteral", text);
        for (int i = 0; node && i < literal->expressions.count; i++) {
            PART(key, literal->is_map_literal ? ((AstExpr **)literal->keys.items)[i] : NULL);
            PART(value, ((AstExpr **)literal->expressions.items)[i]);
            AstExpr *add[3] = { node, key, value };
            node = code_call(typer, "astElement", add, 3, at);
        }
        break;
    }
    case TK_SIZEOF: {
        AstExpr *of = code_type_expr(typer, written_type_of(expr, ((AstSizeof *)expr)->type), at);
        if (!of) return NULL;
        CALL("astSizeof", text, of);
        break;
    }
    case TK_TYPE_VALUE: {
        AstExpr *of = code_type_expr(typer, written_type_of(expr, ((AstTypeValue *)expr)->type), at);
        if (!of) return NULL;
        CALL("astTypeValue", text, of);
        break;
    }
    case TK_DEFAULT:    CALL("astDefault", text); break;
    case TK_EVAL: {
        PART(value, eval_value((AstRun *)expr));
        CALL("astEval", text, value);
        break;
    }
    case TK_INSERT: {
        AstInsert *insert = (AstInsert *)expr;
        PART(code, insert->text);
        PART(inserted, insert->head.replacement);
        CALL("astInsert", text, code, inserted);
        break;
    }
    default: break;
    }
#undef PART
#undef CALL
    if (node == NULL) node = code_call(typer, "astExpr", &text, 1, at);
    if (node == NULL) return NULL;

    // Where it is written
    Pos start = expr->head.start, end = expr->head.end;
    AstExpr *where[7] = { node, tree_integer(typer, start.line, at), tree_integer(typer, start.col, at), tree_integer(typer, start.input_idx, at),
                          tree_integer(typer, end.line, at), tree_integer(typer, end.col, at), tree_integer(typer, end.input_idx, at) };
    node = code_call(typer, "astAt", where, 7, at);
    if (node == NULL) return NULL;
    AstExpr *file = code_file_of(typer, expr->head.file, at);
    if (!file) return NULL;
    AstExpr *facts[5] = { node, file, tree_bool(typer, code_is_generated((Ast *)expr), at), tree_bool(typer, code_is_known(expr), at), tree_bool(typer, code_is_place(expr), at) };
    node = code_call(typer, "astFacts", facts, 5, at);
    if (node == NULL) return NULL;

    Type *type = expr->type;
    if (is_type_of_program(type)) {
        node = code_call(typer, "astTyped", &node, 1, at);
        if (!node) return NULL;
        da_append(&((AstFunctionCall *)node)->type_args, type);
    }
    return node;
}

// The tree of a Code is known while compiling: c, its parts e.g b.left, and a local given one e.g b := c as *ast.BinaryExpr.
// Reading what is known of a part gives a constant e.g b.op is "==" and c.kind is .binary, an if on it is folded (only
// the branch that runs is checked and compiled), and 'insertcode b.left' puts the part in. See docs/compile_time.md

// The lambdas for an ast.Expr<F> that the current function is in use a call that gives a value and an error as its value, so
// they are only read as trees
static void mark_runs_only_as_tree(Typer *typer) {
    for (AstFunctionDefn *f = typer->enclosing_function; f && f->is_code_lambda; f = f->parent_function) f->runs_only_as_tree = true;
}

// The part without a conversion that the compiler put in, which isn't in the code
static AstExpr *code_unwrap(AstExpr *expr) {
    while (expr && expr->head.kind == AST_CAST && (expr->head.flags & AST_FLAG_COMPILER_GENERATED)) expr = ((AstCast *)expr)->expr;
    return expr;
}

// The name of the ast.UnaryOperator of an operator, e.g "not" of !, or NULL when a tree has no node for it
static const char *tree_unary_operator(AstUnary *unary) {
    switch ((int)unary->operator) {
    case OP_NOT:                return "not";
    case OP_UNARY_MINUS:
    case OP_MINUS:              return "negate";
    case OP_BITWISE_NOT:        return "bitNot";
    case OP_ADDRESS_OF:         return "addressOf";
    case OP_POINTER_DEREFERENCE: return "dereference";
    default:                    return NULL;
    }
}

// The expression of a short lambda, e.g u.age >= minAge of u => u.age >= minAge, or NULL
static AstExpr *short_lambda_body(AstFunctionDefn *lambda) {
    if (!lambda->is_short_lambda || !lambda->body || lambda->body->statements.count != 1) return NULL;
    Ast *only = ((Ast **)lambda->body->statements.items)[0];
    return only->kind == AST_RETURN && ((AstReturn *)only)->values.count == 1 ? ((AstExpr **)((AstReturn *)only)->values.items)[0] : NULL;
}

// The value of an eval of an expression, e.g fib(10) of eval fib(10), or NULL for eval { ... }
static AstExpr *eval_value(AstRun *run) {
    if (!run->thunk || !run->thunk->body || run->thunk->body->statements.count != 1) return NULL;
    Ast *only = ((Ast **)run->thunk->body->statements.items)[0];
    return only->kind == AST_RETURN && ((AstReturn *)only)->values.count == 1 ? ((AstExpr **)((AstReturn *)only)->values.items)[0] : NULL;
}

// The value of an arm of a switch expression: the AstSwitchArm in the block of the case
static AstExpr *case_arm_value(AstCase *ast_case) {
    if (!ast_case->block || ast_case->block->statements.count != 1) return NULL;
    Ast *only = ((Ast **)ast_case->block->statements.items)[0];
    return only->kind == AST_SWITCH_ARM ? ((AstSwitchArm *)only)->value : NULL;
}

static int tree_kind_of(AstExpr *expr) {
    expr = code_unwrap(expr);
    switch (expr->head.kind) {
    case AST_LITERAL: {
        AstLiteral *literal = (AstLiteral *)expr;
        switch (literal->kind) {
        case LITERAL_IDENTIFIER: return TK_IDENTIFIER;
        case LITERAL_INTEGER:    return literal->as.flags & VALUE_IS_CHARACTER ? TK_CHAR : TK_INT;
        case LITERAL_FLOAT:      return TK_FLOAT;
        case LITERAL_STRING:     return TK_STRING;
        case LITERAL_BOOLEAN:    return TK_BOOL;
        case LITERAL_NULL:       return TK_NULL;
        default:                 return TK_EXPR;
        }
    }
    case AST_ENUM_LITERAL:  return TK_ENUM_VALUE;
    case AST_UNARY:         return tree_unary_operator((AstUnary *)expr) ? TK_UNARY : TK_EXPR;
    case AST_BINARY:        return tree_operator(((AstBinary *)expr)->operator) ? TK_BINARY : TK_EXPR;
    case AST_MEMBER_ACCESS: return is_literal_identifier(((AstMemberAccess *)expr)->right) ? TK_MEMBER : TK_EXPR;
    case AST_ARRAY_ACCESS:  return TK_INDEX;
    case AST_FUNCTION_CALL: return TK_CALL;
    case AST_CAST:          return TK_CAST;
    case AST_RANGE_EXPR:    return TK_RANGE;
    case AST_SWITCH:        return !((AstSwitch *)expr)->is_expression ? TK_EXPR : ((AstSwitch *)expr)->is_if_then ? TK_IF_EXPR : TK_SWITCH_EXPR;
    case AST_FUNCTION_DEFN: return ((AstFunctionDefn *)expr)->is_lambda ? TK_FUNCTION : TK_EXPR;
    case AST_STRUCT_LITERAL: return TK_STRUCT_LITERAL;
    case AST_ARRAY_LITERAL: return ((AstArrayLiteral *)expr)->is_map_literal ? TK_MAP_LITERAL : TK_ARRAY_LITERAL;
    case AST_SIZEOF:        return TK_SIZEOF;
    case AST_TYPE_VALUE:    return TK_TYPE_VALUE;
    case AST_DEFAULT_VALUE: return TK_DEFAULT;
    case AST_RUN:           return TK_EVAL;
    case AST_INSERT:        return ((AstInsert *)expr)->is_statement ? TK_EXPR : TK_INSERT;
    default:                return TK_EXPR;
    }
}

static const char *code_kind(AstExpr *expr) {
    return tree_kind_names[tree_kind_of(expr)];
}

// The first argument of a call that is in the code: a method call that was checked has its receiver as its first argument
static int code_first_argument(AstFunctionCall *call) {
    return call->is_method_call && call->expression->head.kind == AST_MEMBER_ACCESS && call->arguments.count > 0 ? 1 : 0;
}

// The arguments of a call as they are written, in the order of the parameters: not the receiver of a method call (the
// left of its callee), nor the default values that the typer added
static int code_argument_count(AstFunctionCall *call) {
    int count = 0;
    for (int i = code_first_argument(call); i < call->arguments.count; i++) {
        if (!((AstArgument **)call->arguments.items)[i]->is_default) count++;
    }
    return count;
}

static AstArgument *code_argument(AstFunctionCall *call, int index) {
    for (int i = code_first_argument(call); i < call->arguments.count; i++) {
        AstArgument *arg = ((AstArgument **)call->arguments.items)[i];
        if (arg->is_default) continue;
        if (index-- == 0) return arg;
    }
    return NULL;
}

// The name of the parameter that the argument is given to, e.g "format", or ""
static char *code_argument_name(AstFunctionCall *call, AstArgument *arg) {
    AstFunctionDefn *func = call->func_defn;
    if (!func) return "";
    int index = arg->is_vararg && func->is_variadic ? func->variadic_parameter_index : arg->param_index;
    if (index < 0 || index >= func->parameters.count) return "";
    return ((AstIdentifier **)func->parameters.items)[index]->name;
}

// The variadic parameter of the function that is called, e.g "args" of print, or ""
static char *code_variadic_name(AstFunctionCall *call) {
    AstFunctionDefn *func = call->func_defn;
    if (!func || !func->is_variadic || func->variadic_parameter_index < 0 || func->variadic_parameter_index >= func->parameters.count) return "";
    return ((AstIdentifier **)func->parameters.items)[func->variadic_parameter_index]->name;
}

static bool is_code_node_member(char *name) {
    const char *members[] = { "left", "right", "operand", "callee", "object", "index", "value", "start", "end", "condition", "then", "else", "subject" };
    for (int i = 0; i < (int)(sizeof(members) / sizeof(members[0])); i++) if (strcmp(name, members[i]) == 0) return true;
    return false;
}

// The part that is the member of the part, e.g its left, or NULL
static AstExpr *code_child(AstExpr *part, char *member) {
    AstExpr *expr = code_unwrap(part);
    int kind = tree_kind_of(expr);
#define IS(name) (strcmp(member, name) == 0)
    switch (kind) {
    case TK_BINARY: return IS("left") ? ((AstBinary *)expr)->left : IS("right") ? ((AstBinary *)expr)->right : NULL;
    case TK_UNARY:  return IS("operand") ? ((AstUnary *)expr)->expr : NULL;
    case TK_MEMBER: return IS("object") ? ((AstMemberAccess *)expr)->left : NULL;
    case TK_INDEX:  return IS("object") ? ((AstArrayAccess *)expr)->left : IS("index") ? ((AstArrayAccess *)expr)->index_expr : NULL;
    case TK_CALL:   return IS("callee") ? ((AstFunctionCall *)expr)->expression : NULL;
    case TK_CAST:   return IS("value") ? ((AstCast *)expr)->expr : NULL;
    case TK_RANGE:  return IS("start") ? ((AstRangeExpr *)expr)->start : IS("end") ? ((AstRangeExpr *)expr)->end : NULL;
    case TK_EVAL:   return IS("value") ? eval_value((AstRun *)expr) : NULL;
    case TK_SWITCH_EXPR: return IS("subject") ? ((AstSwitch *)expr)->subject : NULL;
    case TK_IF_EXPR: {
        AstSwitch *sw = (AstSwitch *)expr;
        if (IS("condition")) return sw->subject;
        if (IS("then") && sw->cases.count > 0) return case_arm_value(((AstCase **)sw->cases.items)[0]);
        if (IS("else") && sw->cases.count > 1) return case_arm_value(((AstCase **)sw->cases.items)[1]);
        return NULL;
    }
    default: return NULL;
    }
#undef IS
}

// The part of a Code that the expression is, when it is known while compiling, and the Code parameter it is of
static AstExpr *known_code(Typer *typer, AstExpr *expr, AstIdentifier **from) {
    if (expr == NULL) return NULL;
    switch (expr->head.kind) {
    case AST_LITERAL: {
        if (!is_literal_identifier(expr)) return NULL;
        AstIdentifier *ident = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)expr)->as.value.identifier.name);
        if (ident && ident->code && ident->type && ident->type->kind == TYPE_CODE) { *from = ident; return ident->code; }
        if (ident && ident->known_code) { *from = ident->known_from; return ident->known_code; }
        return NULL;
    }
    case AST_CAST: {   // c as *ast.BinaryExpr is a view of the same part
        AstCast *cast = (AstCast *)expr;
        if (cast->with_ok || cast->is_type_test || cast->is_error_cast || (expr->head.flags & AST_FLAG_COMPILER_GENERATED)) return NULL;
        return known_code(typer, cast->expr, from);
    }
    case AST_MEMBER_ACCESS: {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        if (!is_literal_identifier(ma->right)) return NULL;
        AstExpr *parent = known_code(typer, ma->left, from);
        return parent ? code_child(parent, ((AstLiteral *)ma->right)->as.value.identifier.name) : NULL;
    }
    case AST_ARRAY_ACCESS: {   // call.args[1]
        AstArrayAccess *access = (AstArrayAccess *)expr;
        AstExpr *index = access->index_expr;
        if (access->left->head.kind != AST_MEMBER_ACCESS || index->head.kind != AST_LITERAL || ((AstLiteral *)index)->kind != LITERAL_INTEGER) return NULL;
        AstMemberAccess *ma = (AstMemberAccess *)access->left;
        if (!is_literal_identifier(ma->right) || strcmp(((AstLiteral *)ma->right)->as.value.identifier.name, "args") != 0) return NULL;
        AstExpr *parent = known_code(typer, ma->left, from);
        if (!parent || strcmp(code_kind(parent), "call") != 0) return NULL;
        AstFunctionCall *call = (AstFunctionCall *)code_unwrap(parent);
        long long i = ((AstLiteral *)index)->as.value.integer;
        AstArgument *arg = i >= 0 && i < code_argument_count(call) ? code_argument(call, (int)i) : NULL;
        return arg ? arg->value : NULL;
    }
    default: return NULL;
    }
}

// The type that a known part without a type of its own takes where it is, e.g of 3 in xs.count == 3 the int of the other
// side, as the comparison works it out in that type. Or NULL
static Type *known_code_context(Typer *typer, AstExpr *expr) {
    if (expr->head.kind != AST_MEMBER_ACCESS || !is_literal_identifier(((AstMemberAccess *)expr)->right)) return NULL;
    AstMemberAccess *ma = (AstMemberAccess *)expr;
    char *member = ((AstLiteral *)ma->right)->as.value.identifier.name;
    bool left = strcmp(member, "left") == 0;
    if (!left && strcmp(member, "right") != 0) return NULL;
    AstIdentifier *from = NULL;
    AstExpr *parent = known_code(typer, ma->left, &from);
    if (!parent || code_unwrap(parent)->head.kind != AST_BINARY) return NULL;
    AstBinary *binary = (AstBinary *)code_unwrap(parent);
    AstExpr *other = left ? binary->right : binary->left;
    return other->type && !is_untyped_type(other->type) ? other->type : NULL;
}

// The string that a member of a known part is, e.g "==" of b.op, or NULL
static char *known_code_string(Typer *typer, AstExpr *expr) {
    if (is_literal_identifier(expr)) {   // op of op := b.op
        AstIdentifier *ident = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)expr)->as.value.identifier.name);
        return ident ? ident->known_string : NULL;
    }
    if (expr->head.kind != AST_MEMBER_ACCESS || !is_literal_identifier(((AstMemberAccess *)expr)->right)) return NULL;
    AstMemberAccess *ma = (AstMemberAccess *)expr;
    AstIdentifier *from = NULL;
    AstExpr *part = known_code(typer, ma->left, &from);
    if (!part) return NULL;
    char *member = ((AstLiteral *)ma->right)->as.value.identifier.name;
    AstExpr *node = code_unwrap(part);
    const char *kind = code_kind(node);
    if (strcmp(member, "text") == 0) return code_text(node);
    if (strcmp(member, "kind") == 0) return (char *)kind;
    if (strcmp(member, "name") == 0 && strcmp(kind, "identifier") == 0) return ((AstLiteral *)node)->as.value.identifier.name;
    if (strcmp(member, "name") == 0 && strcmp(kind, "member") == 0) return ((AstLiteral *)((AstMemberAccess *)node)->right)->as.value.identifier.name;
    if (strcmp(member, "name") == 0 && strcmp(kind, "enumValue") == 0) return ((AstEnumLiteral *)node)->identifier->name;
    if (strcmp(member, "op") == 0 && (strcmp(kind, "binary") == 0 || strcmp(kind, "unary") == 0)) return (char *)code_operator(node);   // e.g "add" of .add
    return NULL;
}

// If the condition is known while compiling, and what it is: comparisons of what is known of a Code with literals, e.g
// c.kind == .binary or b.op == "==", and && || ! of those
static bool fold_known_condition(Typer *typer, AstExpr *expr, bool *value, bool *uses_code) {
    switch (expr->head.kind) {
    case AST_LITERAL:
        if (is_literal_identifier(expr)) {   // isComparison of isComparison := b.op == "==" || ...
            AstIdentifier *ident = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)expr)->as.value.identifier.name);
            if (!ident || !ident->known_bool) return false;
            *value = ident->known_bool == 2;
            *uses_code = true;
            return true;
        }
        if (((AstLiteral *)expr)->kind != LITERAL_BOOLEAN) return false;
        *value = ((AstLiteral *)expr)->as.value.boolean;
        return true;
    case AST_UNARY:
        if (((AstUnary *)expr)->operator != OP_NOT || !fold_known_condition(typer, ((AstUnary *)expr)->expr, value, uses_code)) return false;
        *value = !*value;
        return true;
    case AST_BINARY: {
        AstBinary *binary = (AstBinary *)expr;
        TokenType op = binary->operator;
        if (op == TOKEN_LOGICAL_AND || op == TOKEN_LOGICAL_OR) {
            // The left side is worked out first, and the right one only when it decides
            bool left;
            if (!fold_known_condition(typer, binary->left, &left, uses_code)) return false;
            if (left == (op == TOKEN_LOGICAL_OR)) { *value = left; return true; }
            return fold_known_condition(typer, binary->right, value, uses_code);
        }
        if (op != TOKEN_DOUBLE_EQUAL && op != TOKEN_NOT_EQUAL) return false;
        AstExpr *known = binary->left, *other = binary->right;
        char *a = known_code_string(typer, known);
        if (!a) { known = binary->right; other = binary->left; a = known_code_string(typer, known); }
        if (!a) return false;
        // kind and op are enums, e.g c.kind == .binary and b.op == .equal. The others are strings, e.g b.text == "x"
        char *known_member = known->head.kind == AST_MEMBER_ACCESS ? ((AstLiteral *)((AstMemberAccess *)known)->right)->as.value.identifier.name : "";
        bool is_kind = strcmp(known_member, "kind") == 0 || strcmp(known_member, "op") == 0;
        if (is_literal_identifier(known)) {   // op of op := b.op
            AstIdentifier *ident = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)known)->as.value.identifier.name);
            if (ident && ident->type && ident->type->kind == TYPE_ENUM) is_kind = true;
        }
        char *b = NULL;
        if (is_kind && other->head.kind == AST_ENUM_LITERAL && !((AstEnumLiteral *)other)->explicit_type) b = ((AstEnumLiteral *)other)->identifier->name;
        if (!is_kind && other->head.kind == AST_LITERAL && ((AstLiteral *)other)->kind == LITERAL_STRING) b = ((AstLiteral *)other)->as.value.string.data;
        if (!b) return false;
        *uses_code = true;
        bool same = strcmp(a, b) == 0;
        // c.kind == .literal: the kind is one of the values of the group, e.g .int
        if (!same && strcmp(known_member, "kind") == 0) {
            Type *kinds = ast_type(typer, "AstKind", (Ast *)binary);
            AstEnumerator *group = kinds && kinds->kind == TYPE_ENUM ? find_enum_group(((TypeEnum *)kinds)->node, b) : NULL;
            AstEnumerator *etor  = group ? find_enum_member(((TypeEnum *)kinds)->node, a) : NULL;
            same = etor && in_enum_group(etor, group);
        }
        *value = same == (op == TOKEN_DOUBLE_EQUAL);
        return true;
    }
    default: return false;
    }
}

// If the condition of an if is known while compiling. Only then: e.g if true { ... } is an if like any other
static bool fold_condition(Typer *typer, AstExpr *condition, bool *value) {
    if (typer->enclosing_function == NULL) return false;
    bool uses_code = false;
    return fold_known_condition(typer, condition, value, &uses_code) && uses_code;
}

// A type of std/prelude/ast.sd, e.g AstKind
static Type *ast_type(Typer *typer, char *name, Ast *at) {
    Type *type_name = type_alloc(&typer->parser->type_table, sizeof(Type));
    type_name->head      = *at;
    type_name->head.kind = AST_TYPE;
    type_name->kind      = TYPE_NAME;
    type_name->name      = name;
    AstBlock *scope = typer->current_scope;
    typer->current_scope = typer->parser->ast_file->scope;
    Type *type = resolve_type(typer, type_name);
    typer->current_scope = scope;
    return type;
}

// A part of a Code read as a value: the *ast.Code of it (or the type it is viewed as), made where it is read. The node is
// made where the code was written, as the values of a lambda in it use the names there
static Type *check_code_part_value(Typer *typer, AstExpr *read, AstExpr *part, AstIdentifier *from, Type *as_type) {
    if (typer->parser->ast_file == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)read, "Compiler Error: std/prelude/ast.sd isn't in the prelude");
        return NULL;
    }
    AstBlock *scope_before = typer->current_scope;
    AstFile  *file_before  = typer->current_file;
    AstFunctionDefn *function_before = typer->enclosing_function;
    if (from && from->code_scope)    typer->current_scope      = from->code_scope;
    if (from && from->code_file)     typer->current_file       = from->code_file;
    if (from && from->code_function) typer->enclosing_function = from->code_function;
    AstExpr *tree = code_node_of(typer, part, (Ast *)read);
    Type *type = tree ? check_expression(typer, tree, NULL) : NULL;
    typer->current_scope      = scope_before;
    typer->current_file       = file_before;
    typer->enclosing_function = function_before;
    if (!type) return NULL;
    if (as_type && !types_are_equal(as_type, type)) {
        AstCast *cast = ast_allocate(typer->parser, sizeof(AstCast));
        cast->head.head       = read->head;
        cast->head.head.kind  = AST_CAST;
        cast->head.head.flags = AST_FLAG_COMPILER_GENERATED;
        cast->expr            = tree;
        cast->cast_to         = as_type;
        cast->is_as_cast      = true;
        type = check_expression(typer, (AstExpr *)cast, NULL);
        if (!type) return NULL;
        tree = (AstExpr *)cast;
    }
    read->replacement = tree;
    return type;
}

// The pointer to the node that a Code parameter is as a value: *ast.Code, or e.g *ast.FunctionCall of ast.FunctionCall
static Type *code_value_type(Typer *typer, Type *type, Ast *at) {
    TypeCode *code = (TypeCode *)type;
    if (code->node) return pointer_to(typer, (Type *)code->node);
    Type *node = ast_type(typer, "Code", at);
    return node ? pointer_to(typer, node) : NULL;
}

// A Code parameter read as a value: the *ast.Code of its code, or the pointer to the node it takes, e.g *ast.FunctionCall
static Type *check_code_value(Typer *typer, AstLiteral *literal, AstIdentifier *param) {
    // Narrowed by a check of its kind, e.g an *ast.Function after c.kind == .function
    Type *as_type = narrowed_type(typer, param);
    if (!as_type && ((TypeCode *)param->type)->node) as_type = code_value_type(typer, param->type, (Ast *)literal);
    return check_code_part_value(typer, (AstExpr *)literal, param->code, param, as_type);
}

// The code given to a parameter that takes a node of ast, e.g ast.FunctionCall, must be that node: a call
static bool code_is_node(Typer *typer, AstExpr *value, AstIdentifier *param, const char *function) {
    TypeCode *code = (TypeCode *)param->type;
    if (param->type->kind != TYPE_CODE || !code->node_name) return true;
    if (!resolve_code_node(typer, code)) return false;
    if (!code->node) return true;   // ast.Code
    int kind = tree_kind_of(code_unwrap(value));
    Type *node = ast_type(typer, (char *)tree_struct_names[kind], (Ast *)value);
    if (node && node->kind == TYPE_STRUCT && embeds_first((TypeStruct *)node, code->node)) return true;
    const char *kind_name = tree_kind_names[kind];
    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "'%s' of '%s' takes the code of an ast.%s, but this is %s %s",
                     param->name, function, code->node_name, strchr("aeiou", kind_name[0]) ? "an" : "a", kind_name);
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)param, "Here is '%s'", param->name);
    return false;
}

// isComparison := b.op == "==" || b.op == "!=", of a condition that is known while compiling, or op := b.op, of what is
// known of a Code: the local is known too, and a constant where it is read
static bool check_known_value_declaration(Typer *typer, AstDeclaration *decl, AstExpr *value, bool *handled) {
    AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[0];
    if (decl->type) return true;   // e.g ok: bool = ..., which is given values later
    bool known = false, uses_code = false;
    char *text = NULL;
    if (typer->enclosing_function && fold_known_condition(typer, value, &known, &uses_code) && uses_code) {
        ident->known_bool = known ? 2 : 1;
        ident->type       = primitive_type(PRIMITIVE_BOOL);
    } else if (value->head.kind != AST_MEMBER_ACCESS || !is_literal_identifier(((AstMemberAccess *)value)->right) ||
               strcmp(((AstLiteral *)((AstMemberAccess *)value)->right)->as.value.identifier.name, "kind") == 0 ||
               !(text = known_code_string(typer, value))) {
        return true;
    } else if (strcmp(((AstLiteral *)((AstMemberAccess *)value)->right)->as.value.identifier.name, "op") == 0) {
        // op := b.op: a known value of ast.BinaryOperator (or UnaryOperator), by its name, e.g "add"
        AstIdentifier *from = NULL;
        AstExpr *part = known_code(typer, ((AstMemberAccess *)value)->left, &from);
        Type *ops = part ? ast_type(typer, strcmp(code_kind(code_unwrap(part)), "binary") == 0 ? "BinaryOperator" : "UnaryOperator", (Ast *)value) : NULL;
        if (!ops) return true;
        ident->known_string = text;
        ident->type         = ops;
    } else {
        ident->known_string = text;
        ident->type         = (Type *)typer->type_string;
    }
    *handled = true;
    ident->flags     |= IDENTIFIER_IS_CONSTANT;
    decl->flags      |= DECLARATION_CONSTANT;   // Nothing to lower: a read of it is the constant
    decl->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    return true;
}

// b := c as *ast.BinaryExpr, of a part of a Code that is known: b is known too, and isn't a value of the program until it
// is read as one
static bool check_known_declaration(Typer *typer, AstDeclaration *decl, bool *handled) {
    *handled = false;
    if (!(decl->flags & DECLARATION_INFER) || decl->idents.count != 1 || decl->values.count != 1 || typer->parser->ast_file == NULL) return true;
    AstExpr *value = ((AstExpr **)decl->values.items)[0];
    AstIdentifier *from = NULL;
    AstExpr *part = known_code(typer, value, &from);
    if (!part) return check_known_value_declaration(typer, decl, value, handled);
    *handled = true;
    Type *type = NULL;
    if (value->head.kind == AST_CAST) {
        type = resolve_type(typer, ((AstCast *)value)->cast_to);
        if (!type) return false;
        if (type->kind != TYPE_POINTER) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "A part of a Code is a pointer to a node of ast, e.g *ast.BinaryExpr, not a %s", type_to_str(type));
            return false;
        }
    } else if (from && value->head.kind == AST_LITERAL && from->type && from->type->kind == TYPE_CODE) {
        // b := c of a Code parameter c: the type c has, e.g *ast.BinaryExpr after c.kind == .binary, or *ast.FunctionCall
        type = narrowed_type(typer, from);
        if (!type) type = code_value_type(typer, from->type, (Ast *)value);
        if (!type) return false;
    } else {
        Type *code = ast_type(typer, "Code", (Ast *)value);
        if (!code) return false;
        type = pointer_to(typer, code);
    }
    AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[0];
    ident->type       = type;
    ident->known_code = part;
    ident->known_from = from;
    ident->flags     |= IDENTIFIER_IS_CONSTANT;
    decl->flags      |= DECLARATION_CONSTANT;   // Nothing to lower: a read of it is made where it is read
    decl->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    return true;
}

// insertcode c of a Code parameter c, or of a known part of one e.g insertcode b.left: its code, which was checked where it
// was written. Gives NULL when the text isn't one, and sets *handled
static Type *insert_code_parameter(Typer *typer, AstInsert *insert, bool *handled) {
    AstIdentifier *from = NULL;
    AstExpr *expr = known_code(typer, insert->text, &from);
    *handled = expr != NULL;
    if (!expr) return NULL;
    if (expr->head.kind == AST_FUNCTION_DEFN && ((AstFunctionDefn *)expr)->runs_only_as_tree) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)insert, "This lambda can only be read as a tree, not run, as it uses a call that gives a value and an error as its value");
        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)expr, "Here is the lambda");
        return NULL;
    }
    insert->statements = da_init(1, sizeof(Ast *));
    insert->inserted   = true;
    insert->generated  = true;
    if (insert->is_statement) {
        AstExprStmt *stmt = ast_allocate(typer->parser, sizeof(AstExprStmt));
        stmt->head.head = expr->head;
        stmt->head.head.kind = AST_EXPR_STMT;
        stmt->expr = expr;
        da_append(&insert->statements, stmt);
        return primitive_type(PRIMITIVE_VOID);
    }
    // A number e.g 3 of xs.count == 3, or an untyped constant, has the type of the other side, as the comparison has
    AstExpr *number = code_unwrap(expr);
    bool is_number = number->head.kind == AST_LITERAL && (((AstLiteral *)number)->kind == LITERAL_INTEGER || ((AstLiteral *)number)->kind == LITERAL_FLOAT);
    Type *context = expr->type && (is_untyped_type(expr->type) || is_number) ? known_code_context(typer, insert->text) : NULL;
    if (context && is_number && (context->kind == TYPE_INTEGER || context->kind == TYPE_FLOAT)) {
        AstLiteral *copy = ast_allocate(typer->parser, sizeof(AstLiteral));
        *copy = *(AstLiteral *)number;
        copy->head.type = NULL;
        copy->head.replacement = NULL;
        copy->head.head.flags &= ~(AST_FLAG_IS_TYPE_CHECKED | AST_FLAG_OPERAND_CHECKED);
        if (!check_expression(typer, (AstExpr *)copy, context)) return NULL;
        expr = (AstExpr *)copy;
    } else if (context && expr->type && is_untyped_type(expr->type)) {
        AstCast *cast = ast_allocate(typer->parser, sizeof(AstCast));
        cast->head.head       = expr->head;
        cast->head.head.kind  = AST_CAST;
        cast->head.head.flags = AST_FLAG_COMPILER_GENERATED;
        cast->expr            = expr;
        cast->cast_to         = context;
        cast->is_as_cast      = true;
        if (!check_expression(typer, (AstExpr *)cast, NULL)) return NULL;
        expr = (AstExpr *)cast;
    }
    insert->head.replacement = expr;
    return expr->type;
}

// A member of a known part of a Code: its text, kind, op, name and type are constants, and its parts e.g b.left are known.
// Its other members are those of the *ast.Code that it is as a value
static Type *check_code_member(Typer *typer, AstMemberAccess *ma, bool *handled) {
    *handled = false;
    if (!is_literal_identifier(ma->right) || typer->parser->ast_file == NULL) return NULL;
    char *member = ((AstLiteral *)ma->right)->as.value.identifier.name;
    AstIdentifier *from = NULL;
    if (strcmp(member, "count") == 0 && ma->left->head.kind == AST_MEMBER_ACCESS) {   // call.args.count
        AstMemberAccess *args = (AstMemberAccess *)ma->left;
        AstExpr *call = is_literal_identifier(args->right) && strcmp(((AstLiteral *)args->right)->as.value.identifier.name, "args") == 0 ? known_code(typer, args->left, &from) : NULL;
        if (!call || strcmp(code_kind(call), "call") != 0) return NULL;
        AstFunctionCall *checked = (AstFunctionCall *)code_unwrap(call);
        AstExpr *count = tree_integer(typer, code_argument_count(checked), (Ast *)ma);
        *handled = true;
        Type *type = check_expression(typer, count, NULL);
        if (!type) return NULL;
        ma->head.replacement = count;
        return type;
    }
    AstExpr *part = known_code(typer, ma->left, &from);
    if (!part) return NULL;
    AstExpr *node = code_unwrap(part);
    const char *kind = code_kind(node);
    AstExpr *value = NULL;
    Type *wanted = NULL;
    if (strcmp(member, "kind") == 0) {
        AstEnumLiteral *literal = ast_allocate(typer->parser, sizeof(AstEnumLiteral));
        literal->head.head       = ma->head.head;
        literal->head.head.kind  = AST_ENUM_LITERAL;
        literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
        literal->identifier      = ast_allocate(typer->parser, sizeof(AstIdentifier));
        literal->identifier->name = (char *)kind;
        value  = (AstExpr *)literal;
        wanted = ast_type(typer, "AstKind", (Ast *)ma);
        if (!wanted) return NULL;
    } else if (strcmp(member, "type") == 0) {
        value = node->type ? make_type_value(typer, node->type, (Ast *)ma) : tree_null(typer, (Ast *)ma);
    } else if (strcmp(member, "op") == 0 && (strcmp(kind, "binary") == 0 || strcmp(kind, "unary") == 0)) {
        const char *op = code_operator(node);
        if (!op) return NULL;
        value  = tree_enum_value(typer, op, (Ast *)ma);
        wanted = ast_type(typer, strcmp(kind, "binary") == 0 ? "BinaryOperator" : "UnaryOperator", (Ast *)ma);
        if (!wanted) return NULL;
    } else if (strcmp(member, "text") == 0 || strcmp(member, "op") == 0 || strcmp(member, "name") == 0) {
        char *text = known_code_string(typer, (AstExpr *)ma);
        if (!text) {
            *handled = true;
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ma->right, "This code is %s %s, which has no '%s'", strchr("aeiou", kind[0]) ? "an" : "a", kind, member);
            return NULL;
        }
        value = tree_string(typer, text, (Ast *)ma);
    } else if (is_code_node_member(member)) {
        AstExpr *child = code_child(node, member);
        if (!child) {
            *handled = true;
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ma->right, "This code is %s %s, which has no '%s'", strchr("aeiou", kind[0]) ? "an" : "a", kind, member);
            return NULL;
        }
        *handled = true;
        return check_code_part_value(typer, (AstExpr *)ma, child, from, NULL);
    } else {
        return NULL;
    }
    *handled = true;
    Type *type = check_expression(typer, value, wanted);
    if (!type) return NULL;
    ma->head.replacement = value;
    return type;
}

// compiler.error, warning, info or hint of std/prelude/compiler.sd
static bool is_compiler_report(Typer *typer, AstFunctionDefn *func_defn) {
    if (typer->parser->compiler_file == NULL || func_defn->identifier == NULL || func_defn->head.head.file != typer->parser->compiler_file) return false;
    char *name = func_defn->identifier->name;
    return strcmp(name, "error") == 0 || strcmp(name, "warning") == 0 || strcmp(name, "info") == 0 || strcmp(name, "hint") == 0;
}

// If the check is of the body of a copy of a function with Code parameters, not of a lambda in it
static bool is_in_code_copy(Typer *typer) {
    AstFunctionDefn *function = typer->enclosing_function;
    return function && function->generic_function && function->generic_function->has_code_params && typer->code_call;
}

// The text that a value of a report is while compiling: a literal, what is known of a Code e.g b.op, or the text of a
// known part e.g b.left. Or NULL
static char *known_report_value(Typer *typer, AstExpr *value) {
    AstIdentifier *from = NULL;
    AstExpr *part = known_code(typer, value, &from);
    if (part) return code_text(code_unwrap(part));
    char *known = known_code_string(typer, value);
    if (known) return known;
    while (value->head.kind == AST_CAST && (value->head.flags & AST_FLAG_COMPILER_GENERATED)) value = ((AstCast *)value)->expr;
    if (value->replacement) value = value->replacement;
    while (value->head.kind == AST_CAST && (value->head.flags & AST_FLAG_COMPILER_GENERATED)) value = ((AstCast *)value)->expr;
    if (value->head.kind != AST_LITERAL) return NULL;
    AstLiteral *literal = (AstLiteral *)value;
    switch (literal->kind) {
    case LITERAL_STRING:  return literal->as.value.string.data;
    case LITERAL_INTEGER: { char *text = malloc(32); snprintf(text, 32, "%lld", (long long)literal->as.value.integer); return text; }
    case LITERAL_FLOAT:   { char *text = malloc(32); snprintf(text, 32, "%g", literal->as.value.floating); return text; }
    case LITERAL_BOOLEAN: return literal->as.value.boolean ? "true" : "false";
    case LITERAL_NULL:    return "null";
    default: return NULL;
    }
}

// compiler.error(at, format, values...) in a copy of a function with Code parameters: reported while compiling, at the
// part of the code given, or at the call of the function. The call isn't a part of the program
static Type *check_compiler_report(Typer *typer, AstFunctionCall *call, AstFunctionDefn *func_defn) {
    Parser *parser = typer->parser;
    char *name = func_defn->identifier->name;
    if (typer->runtime_branch_depth > 0) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)call, "compiler.%s is reported while compiling, but this one is in an if, a loop or a switch that runs in the program", name);
        report_error_ast(parser, LABEL_HINT, NULL, "Put it in an if of what is known of a Code, e.g if b.op == \"/\" { ... }");
        return NULL;
    }
    int count = call->arguments.count;
    if (count < 2) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)call, "compiler.%s takes where, a format and its values", name);
        return NULL;
    }
    AstExpr **values = malloc(count * sizeof(AstExpr *));
    for (int i = 0; i < count; i++) {
        AstArgument *arg = ((AstArgument **)call->arguments.items)[i];
        if (arg->ident || arg->is_vararg) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)arg, "The values of compiler.%s are given in their order, without spreading", name);
            return NULL;
        }
        values[i] = arg->value;
    }

    // Where: a part of a Code, or null for the call of the function
    Ast *at = (Ast *)typer->code_call;
    AstIdentifier *from = NULL;
    AstExpr *part = known_code(typer, values[0], &from);
    if (part) at = (Ast *)part;
    else if (!(values[0]->head.kind == AST_LITERAL && ((AstLiteral *)values[0])->kind == LITERAL_NULL)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)values[0], "This is where compiler.%s reports: a part of a Code, e.g b.left, or null for the call", name);
        return NULL;
    }

    // The format and its values, known while compiling
    for (int i = 1; i < count; i++) {
        if (known_code(typer, values[i], &from)) continue;
        if (!check_expression(typer, values[i], i == 1 ? (Type *)typer->type_string : NULL)) return NULL;
    }
    char *format = known_report_value(typer, values[1]);
    if (format == NULL || values[1]->type == NULL || values[1]->type->kind != TYPE_STRING) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)values[1], "The format of compiler.%s is known while compiling: a string literal, or e.g b.op", name);
        return NULL;
    }
    StringBuilder text = sb_init(64);
    int next = 2, places = 0;
    for (char *c = format; *c; c++) {
        if (c[0] == '\\' && c[1] == '%') { sb_append(&text, "%%"); c++; continue; }
        if (*c == '%') places++;
        if (*c != '%' || next >= count) { sb_append(&text, "%c", *c); continue; }
        char *value = known_report_value(typer, values[next]);
        if (!value) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)values[next], "The values of compiler.%s are known while compiling: literals, or what is known of a Code, e.g b.op or b.left", name);
            return NULL;
        }
        sb_append(&text, "%s", value);
        next++;
    }
    if (places != count - 2) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)values[1], "The format has %d %s for values, but %d %s given", places, places == 1 ? "place" : "places", count - 2, count - 2 == 1 ? "value is" : "values are");
        report_error_ast(parser, LABEL_HINT, NULL, "Each %% is the place of the next value. Write \\%% for a %% of the text");
        return NULL;
    }

    const char *label = strcmp(name, "error") == 0 ? LABEL_ERROR : strcmp(name, "warning") == 0 ? LABEL_WARNING : strcmp(name, "info") == 0 ? LABEL_NOTE : LABEL_HINT;
    report_error_ast(parser, label, at, "%s", sb_to_string(&text));
    if (label == LABEL_ERROR) {
        typer->code_call_reported = true;
        return NULL;
    }
    call->is_compile_time_only = true;
    call->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    call->head.type = primitive_type(PRIMITIVE_VOID);
    return call->head.type;
}

//
// Checks of calls in the library, e.g @compiler.CheckCalls: once a function is checked, its typed tree is exported into a
// session of the interpreter, and compiler.functionChecked of std/prelude/compiler.sd is given it, when the function calls
// functions with attributes (function.calls, each with the attribute values of the function it calls). The tree is
// baked here into memory of the interpreter, like the value of an eval the other way (run_function_checked in
// ir_interp.c)
//

static bool ensure_checked_for_run(void *context, AstFunctionDefn *func);

bool run_function_checked(Parser *parser, AstFunctionDefn *runner, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context,
                          uint8_t *tree, int64_t tree_size, RunReloc *relocs, int reloc_count, int *allocators, int allocator_count,
                          int *node_offsets, Ast **node_asts, int node_count, Ast *at);

// If the attribute is one of std/prelude/compiler.sd, e.g compiler.CheckCalls: it is for the compiler, while compiling, and
// isn't one of the attributes of the program
// An attribute struct with an attribute of the compiler on it, e.g fmt.FormatLike with @compiler.CheckCalls(checkFormat),
// is one too. Its attribute values must be checked
bool attribute_is_for_compiler(Parser *parser, Type *type) {
    if (!type || type->kind != TYPE_STRUCT || parser->compiler_file == NULL) return false;
    AstStruct *node = ((TypeStruct *)type)->node;
    if (!node) return false;
    if (node->head.file == parser->compiler_file) return true;
    if (!node->identifier) return false;
    for (int i = 0; i < node->identifier->attributes.count; i++) {
        AstStructLiteral *meta = ((AstStructLiteral **)node->identifier->attributes.items)[i];
        Type *meta_type = meta->head.type;
        if (meta_type && meta_type->kind == TYPE_STRUCT && ((TypeStruct *)meta_type)->node && ((TypeStruct *)meta_type)->node->head.file == parser->compiler_file) return true;
    }
    return false;
}

static bool is_compile_time_attribute(Typer *typer, Type *type) {
    if (!type || type->kind != TYPE_STRUCT || typer->parser->compiler_file == NULL) return false;
    AstStruct *node = ((TypeStruct *)type)->node;
    if (!node) return false;
    // The attributes of the struct may not be checked yet, e.g of fmt.FormatLike when print is called before it is checked
    if (node->identifier && node->head.file != typer->parser->compiler_file) {
        for (int i = 0; i < node->identifier->attributes.count; i++) {
            AstStructLiteral *meta = ((AstStructLiteral **)node->identifier->attributes.items)[i];
            if (meta->head.type) continue;
            AstBlock *scope = typer->current_scope;
            AstFile  *file  = typer->current_file;
            typer->current_scope = node->head.file && node->head.file->scope ? node->head.file->scope : scope;
            typer->current_file  = node->head.file ? node->head.file : file;
            check_attribute_value(typer, meta);
            typer->current_scope = scope;
            typer->current_file  = file;
        }
    }
    return attribute_is_for_compiler(typer->parser, type);
}

// The identifier of the function, with its attribute values checked, or NULL when it has none
static AstIdentifier *function_attributes(Typer *typer, AstFunctionDefn *func_defn) {
    if (func_defn->generic_function) func_defn = func_defn->generic_function;   // An instance has the attributes of its generic function
    AstIdentifier *ident = func_defn->identifier;
    if (!ident || ident->attributes.count == 0) return NULL;
    for (int i = 0; i < ident->attributes.count; i++) {
        AstStructLiteral *value = ((AstStructLiteral **)ident->attributes.items)[i];
        if (value->head.type) continue;
        // Checked with the declaration, which isn't yet when the function is called in its own file before it
        AstBlock *scope = typer->current_scope;
        AstFile  *file  = typer->current_file;
        typer->current_scope = ident->head.file ? ident->head.file->scope : scope;
        typer->current_file  = ident->head.file ? ident->head.file : file;
        bool ok = check_attribute_value(typer, value);
        typer->current_scope = scope;
        typer->current_file  = file;
        if (!ok) return NULL;
    }
    return ident;
}

// The calls of functions with attributes in the functions that are being checked. A function can be checked while
// another one is, e.g one that it calls, so it is a stack: each function takes the calls from where it started
typedef struct AttributedCall { AstFunctionCall *call; AstIdentifier *callee; } AttributedCall;
static IrArray(AttributedCall) attributed_calls;

static void record_attributed_call(Typer *typer, AstFunctionCall *call, AstFunctionDefn *func_defn) {
    Parser *parser = typer->parser;
    if (!parser->compiler_file || !parser->ast_file || !typer->enclosing_function) return;
    AstIdentifier *callee = function_attributes(typer, func_defn);
    if (!callee) return;
    AttributedCall entry = { call, callee };
    ir_array_push(attributed_calls, entry);
}

// The members of trees that the baker writes
typedef enum TreeMember {
    TM_KIND, TM_TYPE, TM_TEXT, TM_OP, TM_OPERAND, TM_LEFT, TM_RIGHT, TM_NAME, TM_PARAMETER, TM_CONSTANT, TM_CALLEE, TM_VARIADIC,
    TM_ARGS, TM_NAMES, TM_IS_LAMBDA, TM_PARAM_NAMES, TM_BODY, TM_ATTRIBUTES, TM_CALLS, TM_STATEMENTS, TM_PARTS, TM_VALUE,
    TM_BASE, TM_OBJECT, TM_INDEX, TM_OPTIONAL, TM_NAMED, TM_IS_METHOD_CALL, TM_THROWS, TM_WITH_OK, TM_START, TM_END,
    TM_INCLUSIVE, TM_CONDITION, TM_THEN, TM_ELSE, TM_SUBJECT, TM_ARMS, TM_VALUES, TM_IS_ELSE, TM_IS_EXHAUSTIVE, TM_ELEMENTS,
    TM_KEYS, TM_CODE, TM_INSERTED, TM_IS_SHORT, TM_PARENT, TM_LOCATION, TM_GENERATED, TM_IS_KNOWN, TM_IS_PLACE, TM_DECLARATION,
    TM_FUNCTION, TM_PARAMS, TM_TYPE_PARAMS, TM_CAPTURES, TM_DEFAULT, TM_IS_VARIADIC, TM_IS_CODE, TM_IS_METHOD, TM_IS_EXTERN,
    TM_TO, TM_WRITTEN, TM_OF, TM_TYPE_ARGS, TM_RESULTS, TM_RECEIVER_TYPE, TM_DECLARED, TM_COUNT
} TreeMember;

static const char *tree_member_names[TM_COUNT] = {
    "kind", "type", "text", "op", "operand", "left", "right", "name", "parameter", "constant", "callee", "variadic",
    "args", "names", "isLambda", "paramNames", "body", "attributes", "calls", "statements", "parts", "value",
    "base", "object", "index", "optional", "named", "isMethodCall", "throws", "withOk", "start", "end",
    "inclusive", "condition", "then", "else", "subject", "arms", "values", "isElse", "isExhaustive", "elements",
    "keys", "code", "inserted", "isShort", "parent", "location", "generated", "isKnown", "isPlace", "declaration",
    "function", "params", "typeParams", "captures", "default", "isVariadic", "isCode", "isMethod", "isExtern",
    "to", "written", "of", "typeArgs", "results", "receiverType", "declared",
};

// What a tree is made of, found once: the types of std/prelude/ast.sd, the values of AstKind, where the members of each
// kind are and the layout of a list
typedef struct TreeLayout {
    Parser          *parser;                       // Of the compiler it was found for
    AstFunctionDefn *runner;                       // compiler.functionChecked
    TypeStruct      *types[TK_COUNT];              // Of each kind, e.g Identifier of .identifier
    int              kinds[TK_COUNT];              // The value of each AstKind
    int              offsets[TK_COUNT][TM_COUNT];  // Of each member of each kind, or -1 when it has none
    int              sizes[TK_COUNT][TM_COUNT];    // Of the ints, at most 8
    int              list_data, list_count, list_capacity, list_allocator;
    TypeEnum        *binary_operators, *unary_operators;   // ast.BinaryOperator and ast.UnaryOperator
    int              unary_ops[3];                         // The values of .not, .negate and .spread
    int              location_start, location_end;         // Of Location: where its start and end Positions are
    int              position_line, position_column, position_index, position_size;   // Of Position
    int              location_file;                        // Of Location: its *File
    TypeStruct      *file;                                 // ast.File, and where its members are
    int              file_path, file_text, file_namespace, file_generated, file_standard;
} TreeLayout;

static TreeLayout tree_layout;

typedef struct TreeBaker {
    Typer       *typer;
    uint8_t     *data;         // The tree is one blob: its nodes, strings and lists, which point at each other by offsets
    int64_t      size;
    int64_t      capacity;
    IrArray(RunReloc) relocs;
    DynamicArray allocators;   // of int: the offset of the Allocator of each list
    DynamicArray node_offsets; // of int
    DynamicArray node_asts;    // of Ast *
    // The calls of functions with attributes: a hash table of the calls (by their address), and the node of each, or -1
    AttributedCall *calls;
    int            *call_nodes;
    int            *call_table;   // The index of a call + 1, or 0
    int             call_count, call_table_size;
    DynamicArray    file_asts, file_nodes;       // of AstFile * and int: the File of each file, made once
    DynamicArray    param_idents, param_nodes;   // of AstIdentifier * and int: the Parameter of each parameter, for declaration
    DynamicArray    callee_defns, callee_nodes;  // of AstFunctionDefn * and int: the Function of each function a call calls
} TreeBaker;

// Zeroed bytes of the tree at its alignment: their offset. The buffer is used again for the next tree, so the bytes are
// zeroed here
static int baker_allocate(TreeBaker *B, int64_t size, int align) {
    int64_t at = (B->size + align - 1) / align * align;
    if (at + size > B->capacity) {
        int64_t capacity = B->capacity ? B->capacity * 2 : 4096;
        while (capacity < at + size) capacity *= 2;
        B->data = realloc(B->data, capacity);
        B->capacity = capacity;
    }
    memset(B->data + B->size, 0, at + size - B->size);
    B->size = at + size;
    return (int)at;
}

// A pointer at the offset to the offset 'target' of the tree, or to a global of the program (target < 0)
static void baker_reloc(TreeBaker *B, int offset, int target, IrGlobalSource kind, void *source) {
    RunReloc reloc = { offset, target >= 0 ? 0 : -1, kind, source, NULL, target >= 0 ? target : 0 };
    ir_array_push(B->relocs, reloc);
}

static AstIdentifier *tree_member(TypeStruct *type, const char *name) {
    DynamicArray members = type->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        if (strcmp(member->name, name) == 0) return member;
    }
    return NULL;
}

// The offset of the member in a node of the type, also of one of its embedded struct, e.g kind of the head of each node
// (@embed head: Code). -1 when it has none
static int tree_member_offset(TypeStruct *type, const char *name, AstIdentifier **found) {
    AstIdentifier *member = tree_member(type, name);
    if (member) { *found = member; return member->member_offset; }
    DynamicArray members = type->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *embedded = ((AstIdentifier **)members.items)[i];
        if (!(embedded->flags & IDENTIFIER_IS_EMBEDDED) || !embedded->type || embedded->type->kind != TYPE_STRUCT) continue;
        int inner = tree_member_offset((TypeStruct *)embedded->type, name, found);
        if (inner >= 0) return embedded->member_offset + inner;
    }
    *found = NULL;
    return -1;
}

// A string at the offset, of the text and its length. The text isn't copied: it is the compiler's own, e.g of the file or
// a name, which stays as long as the compiler runs
static void baker_string(TreeBaker *B, int offset, const char *text, int64_t length) {
    if (length > 0) memcpy(B->data + offset, &text, 8);
    memcpy(B->data + offset + 8, &length, 8);
}

static void baker_cstring(TreeBaker *B, int offset, const char *text) {
    baker_string(B, offset, text, text ? (int64_t)strlen(text) : 0);
}

// The member of the node of the kind: an int, a string or another node of the tree
static void baker_set_int(TreeBaker *B, int node, int kind, TreeMember member, int64_t value) {
    int offset = tree_layout.offsets[kind][member];
    if (offset >= 0) memcpy(B->data + node + offset, &value, tree_layout.sizes[kind][member]);   // Little endian
}

static void baker_set_string(TreeBaker *B, int node, int kind, TreeMember member, const char *text) {
    int offset = tree_layout.offsets[kind][member];
    if (offset >= 0) baker_cstring(B, node + offset, text);
}

static void baker_set_node(TreeBaker *B, int node, int kind, TreeMember member, int target) {
    int offset = tree_layout.offsets[kind][member];
    if (offset >= 0) baker_reloc(B, node + offset, target, IR_SOURCE_NONE, NULL);
}

// Room for the elements of a list: 16 zero bytes before them tell RunData of allocator.sd that they are data, not one of
// its blocks of the heap
static int baker_list_elements(TreeBaker *B, int64_t size) {
    baker_allocate(B, 16, 8);
    return baker_allocate(B, size, 8);
}

// The list [..]T of the member, of the elements (or -1 when it is empty). Its Allocator is RunData, which the session puts
// in, so it copies the elements to the heap when it grows
static void baker_list(TreeBaker *B, int node, int kind, TreeMember member, int elements, int64_t count) {
    int offset = tree_layout.offsets[kind][member];
    if (offset < 0) return;
    offset += node;
    memcpy(B->data + offset + tree_layout.list_count, &count, 8);
    memcpy(B->data + offset + tree_layout.list_capacity, &count, 8);
    if (elements >= 0) baker_reloc(B, offset + tree_layout.list_data, elements, IR_SOURCE_NONE, NULL);
    da_append(&B->allocators, (int){ offset + tree_layout.list_allocator });
}

static int ast_kind_value(TypeEnum *kinds, const char *name) {
    for (int i = 0; i < kinds->node->enumerators.count; i++) {
        AstEnumerator *e = ((AstEnumerator **)kinds->node->enumerators.items)[i];
        if (strcmp(e->name, name) == 0) return e->value;
    }
    return 0;
}

// The constant that an identifier names, e.g the "% of %" of LINE :: "% of %", when it is a number, a bool, a string or an
// enum value, or NULL
static AstExpr *baker_constant_of(TreeBaker *B, AstLiteral *literal) {
    AstIdentifier *ident = literal->as.value.identifier.resolved_identifier;
    if (!ident) ident = lookup_from_scope(B->typer->parser, B->typer->current_scope, literal->as.value.identifier.name);
    if (!ident || !(ident->flags & IDENTIFIER_IS_CONSTANT) || !ident->decl || !(ident->decl->flags & DECLARATION_CONSTANT) || ident->decl->values.count != 1) return NULL;
    if (!ident->type) return NULL;
    TypeKind kind = ident->type->kind;
    if (kind != TYPE_INTEGER && kind != TYPE_FLOAT && kind != TYPE_BOOL && kind != TYPE_STRING && kind != TYPE_ENUM) return NULL;
    return ((AstExpr **)ident->decl->values.items)[0];
}

// The index of the call in the calls of functions with attributes, or -1
static int baker_call_index(TreeBaker *B, AstFunctionCall *call) {
    if (B->call_table_size == 0) return -1;
    uintptr_t mask = B->call_table_size - 1;
    for (uintptr_t at = ((uintptr_t) call >> 4) & mask; B->call_table[at]; at = (at + 1) & mask) {
        if (B->calls[B->call_table[at] - 1].call == call) return B->call_table[at] - 1;
    }
    return -1;
}

static int baker_node(TreeBaker *B, AstExpr *expr, int depth, bool in_spread);
static int baker_block(TreeBaker *B, AstBlock *block, int depth);
static void baker_function_parts(TreeBaker *B, int node, AstFunctionDefn *func, int depth, bool with_defaults);
static int baker_callee(TreeBaker *B, AstFunctionDefn *func, int depth);

// The File of a file, made once: its offset
static int baker_file(TreeBaker *B, AstFile *file) {
    for (int i = 0; i < B->file_asts.count; i++) {
        if (((AstFile **)B->file_asts.items)[i] == file) return ((int *)B->file_nodes.items)[i];
    }
    AstFile *of = file->generated_for ? file->generated_for : file;
    int node = baker_allocate(B, tree_layout.file->head.size, 8);
    baker_cstring(B, node + tree_layout.file_path, file->absolute_path);
    if (file->text) baker_cstring(B, node + tree_layout.file_text, file->text);
    baker_cstring(B, node + tree_layout.file_namespace, of->ns && of->ns->name ? of->ns->name : "");
    B->data[node + tree_layout.file_generated] = file->generated_for != NULL;
    B->data[node + tree_layout.file_standard]  = is_std_file(of);
    da_append(&B->file_asts, file);
    da_append(&B->file_nodes, node);
    return node;
}

// Where the node of the Ast is written: its Location
static void baker_location(TreeBaker *B, int node, int kind, Ast *ast) {
    int at = tree_layout.offsets[kind][TM_LOCATION];
    if (at < 0) return;
    if (ast->file) baker_reloc(B, node + at + tree_layout.location_file, baker_file(B, ast->file), IR_SOURCE_NONE, NULL);
    Pos ends[2] = { ast->start, ast->end };
    int offsets[2] = { tree_layout.location_start, tree_layout.location_end };
    for (int i = 0; i < 2; i++) {
        int64_t line = ends[i].line, column = ends[i].col, index = ends[i].input_idx;
        int size = tree_layout.position_size;   // Little endian
        memcpy(B->data + node + at + offsets[i] + tree_layout.position_line,   &line,   size);
        memcpy(B->data + node + at + offsets[i] + tree_layout.position_column, &column, size);
        memcpy(B->data + node + at + offsets[i] + tree_layout.position_index,  &index,  size);
    }
}

// The parent of a node, which every node has at the same place, in its Code
static void baker_set_parent(TreeBaker *B, int part, int parent) {
    int at = tree_layout.offsets[TK_EXPR][TM_PARENT];
    if (at >= 0 && part >= 0 && parent >= 0) baker_reloc(B, part + at, parent, IR_SOURCE_NONE, NULL);
}

// The node of a part, e.g the left of a binary, as the member of the node. Nothing when there is no part
static void baker_part(TreeBaker *B, int node, int kind, TreeMember member, AstExpr *expr, int depth) {
    if (!expr) return;
    int part = baker_node(B, expr, depth + 1, false);
    baker_set_node(B, node, kind, member, part);
    baker_set_parent(B, part, node);
}

// The nodes of the parts as the list of the member, e.g the elements of an array literal
static void baker_parts(TreeBaker *B, int node, int kind, TreeMember member, AstExpr **exprs, int count, int depth) {
    int elements = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        int part = baker_node(B, exprs[i], depth + 1, false);
        baker_reloc(B, elements + i * 8, part, IR_SOURCE_NONE, NULL);
        baker_set_parent(B, part, node);
    }
    baker_list(B, node, kind, member, elements, count);
}

static void baker_set_float(TreeBaker *B, int node, int kind, TreeMember member, double value) {
    int offset = tree_layout.offsets[kind][member];
    if (offset >= 0) memcpy(B->data + node + offset, &value, 8);
}

// A node of the kind for the Ast, with its kind, text and location: its offset
static int baker_new_node(TreeBaker *B, Ast *ast, int kind, const char *text, int length) {
    int node = baker_allocate(B, tree_layout.types[kind]->head.size, 8);
    da_append(&B->node_offsets, node);
    da_append(&B->node_asts, ast);
    baker_set_int(B, node, kind, TM_KIND, tree_layout.kinds[kind]);
    int text_at = tree_layout.offsets[kind][TM_TEXT];
    if (text && length > 0 && text_at >= 0) baker_string(B, node + text_at, text, length);
    baker_location(B, node, kind, ast);
    baker_set_int(B, node, kind, TM_GENERATED, code_is_generated(ast));
    return node;
}

// The TypeExpr of a written type: its text, its Type and where it is: its offset
static int baker_type_expr(TreeBaker *B, WrittenType written) {
    Ast *where = ast_allocate(B->typer->parser, sizeof(Ast));   // Kept, for the reports at the node
    where->kind  = AST_TYPE;
    where->file  = written.file;
    where->start = written.start;
    where->end   = written.end;
    char *text = written_text(written);
    int node = baker_new_node(B, where, TK_TYPE_EXPR, text, strlen(text));
    if (is_type_of_program(written.type) && tree_layout.offsets[TK_TYPE_EXPR][TM_TYPE] >= 0) {
        baker_reloc(B, node + tree_layout.offsets[TK_TYPE_EXPR][TM_TYPE], -1, IR_SOURCE_TYPE_INFO, written.type);
    }
    return node;
}

// The TypeExpr of a written type as the member of a node
static void baker_type_part(TreeBaker *B, int node, int kind, TreeMember member, WrittenType written) {
    int part = baker_type_expr(B, written);
    baker_set_node(B, node, kind, member, part);
    baker_set_parent(B, part, node);
}

// The TypeExprs of written types as the list of the member of a node
static void baker_type_list(TreeBaker *B, int node, int kind, TreeMember member, WrittenType *written, int count) {
    int elements = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        int part = baker_type_expr(B, written[i]);
        baker_reloc(B, elements + i * 8, part, IR_SOURCE_NONE, NULL);
        baker_set_parent(B, part, node);
    }
    baker_list(B, node, kind, member, elements, count);
}

// The parts of a Function that aren't its body: its parameters (each a Parameter, which the names of it in the body are
// declared by), names of the parameters, type parameters, captures and attributes. The defaults of the parameters of a
// function that a call calls are left out of the functions that they call, so it ends (with_defaults)
static void baker_function_parts(TreeBaker *B, int node, AstFunctionDefn *func, int depth, bool with_defaults) {
    AstFunctionDefn *declared = declared_function(func);
    baker_set_int(B, node, TK_FUNCTION, TM_IS_METHOD, declared->is_method);
    baker_set_int(B, node, TK_FUNCTION, TM_IS_EXTERN, declared->is_extern);

    int count  = func->parameters.count;
    int names  = count > 0 ? baker_list_elements(B, count * 16) : -1;
    int params = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)func->parameters.items)[i];
        baker_cstring(B, names + i * 16, ident->name);
        int length = 0;
        const char *text = ident->decl ? code_text_span((AstExpr *)ident->decl, &length) : ident->name;
        if (!ident->decl) length = strlen(ident->name);
        int param = baker_new_node(B, ident->decl ? (Ast *)ident->decl : (Ast *)ident, TK_PARAMETER, text, length);
        baker_set_parent(B, param, node);
        baker_set_string(B, param, TK_PARAMETER, TM_NAME, ident->name);
        baker_set_int(B, param, TK_PARAMETER, TM_IS_VARIADIC, func->is_variadic && i == func->variadic_parameter_index);
        baker_set_int(B, param, TK_PARAMETER, TM_IS_CODE, ident->type && ident->type->kind == TYPE_CODE);
        AstExpr *fallback = parameter_default(ident);
        if (with_defaults && fallback && fallback->type) baker_part(B, param, TK_PARAMETER, TM_DEFAULT, fallback, depth);
        WrittenType written = written_parameter_type(ident);
        if (written.file) baker_type_part(B, param, TK_PARAMETER, TM_DECLARED, written);
        baker_reloc(B, params + i * 8, param, IR_SOURCE_NONE, NULL);
        da_append(&B->param_idents, ident);
        da_append(&B->param_nodes, param);
    }
    baker_list(B, node, TK_FUNCTION, TM_PARAM_NAMES, names, count);
    baker_list(B, node, TK_FUNCTION, TM_PARAMS, params, count);
    if (declared->is_method && count > 0) baker_type_part(B, node, TK_FUNCTION, TM_RECEIVER_TYPE, written_receiver_type(func));

    int result_count = func->return_types.count;
    if (result_count > 0) {
        WrittenType *results = malloc(result_count * sizeof(WrittenType));
        written_results(func, results, result_count);
        baker_type_list(B, node, TK_FUNCTION, TM_RESULTS, results, result_count);
        free(results);
    }

    count = declared->type_params.count;
    int type_params = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)declared->type_params.items)[i];
        int param = baker_new_node(B, (Ast *)ident, TK_TYPE_PARAMETER, ident->name, strlen(ident->name));
        baker_set_parent(B, param, node);
        baker_set_string(B, param, TK_TYPE_PARAMETER, TM_NAME, ident->name);
        baker_reloc(B, type_params + i * 8, param, IR_SOURCE_NONE, NULL);
    }
    baker_list(B, node, TK_FUNCTION, TM_TYPE_PARAMS, type_params, count);

    count = func->captures.count;
    int captures = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)func->captures.items)[i];
        int capture = baker_new_node(B, (Ast *)ident, TK_IDENTIFIER, ident->name, strlen(ident->name));
        baker_set_parent(B, capture, node);
        baker_set_string(B, capture, TK_IDENTIFIER, TM_NAME, ident->name);
        baker_set_int(B, capture, TK_IDENTIFIER, TM_PARAMETER, -1);
        baker_reloc(B, captures + i * 8, capture, IR_SOURCE_NONE, NULL);
    }
    baker_list(B, node, TK_FUNCTION, TM_CAPTURES, captures, count);

    DynamicArray *values = declared->identifier ? &declared->identifier->attributes : NULL;
    count = values ? values->count : 0;
    int attributes = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        AstStructLiteral *value = ((AstStructLiteral **)values->items)[i];
        const char *name = attribute_name(value);
        int attribute = baker_new_node(B, (Ast *)value, TK_ATTRIBUTE, name, strlen(name));
        baker_set_parent(B, attribute, node);
        baker_set_string(B, attribute, TK_ATTRIBUTE, TM_NAME, (char *)name);
        int n = value->initializers.count;
        int args  = n > 0 ? baker_list_elements(B, n * 8) : -1;
        int arg_names = n > 0 ? baker_list_elements(B, n * 16) : -1;
        for (int j = 0; j < n; j++) {
            AstStructInitializer *init = ((AstStructInitializer **)value->initializers.items)[j];
            int arg = baker_node(B, init->value, depth + 1, false);
            baker_set_parent(B, arg, attribute);
            baker_reloc(B, args + j * 8, arg, IR_SOURCE_NONE, NULL);
            baker_cstring(B, arg_names + j * 16, initializer_name(init));
        }
        baker_list(B, attribute, TK_ATTRIBUTE, TM_ARGS, args, n);
        baker_list(B, attribute, TK_ATTRIBUTE, TM_NAMES, arg_names, n);
        baker_reloc(B, attributes + i * 8, attribute, IR_SOURCE_NONE, NULL);
    }
    baker_list(B, node, TK_FUNCTION, TM_ATTRIBUTES, attributes, count);
}

// The Function that a call calls, without its body, made once for each function: its offset
static int baker_callee(TreeBaker *B, AstFunctionDefn *func, int depth) {
    for (int i = 0; i < B->callee_defns.count; i++) {
        if (((AstFunctionDefn **)B->callee_defns.items)[i] == func) return ((int *)B->callee_nodes.items)[i];
    }
    AstFunctionDefn *declared = declared_function(func);
    char *name = declared->identifier ? declared->identifier->name : "";
    int node = baker_new_node(B, (Ast *)declared, TK_FUNCTION, name, strlen(name));
    da_append(&B->callee_defns, func);   // Before its parts, whose defaults can call it
    da_append(&B->callee_nodes, node);
    if (func->head.type && func->head.type->kind == TYPE_FUNCTION && tree_layout.offsets[TK_FUNCTION][TM_TYPE] >= 0) {
        baker_reloc(B, node + tree_layout.offsets[TK_FUNCTION][TM_TYPE], -1, IR_SOURCE_TYPE_INFO, func->head.type);
    }
    baker_set_string(B, node, TK_FUNCTION, TM_NAME, name);
    // The defaults of its parameters, but not of the functions that they call
    static int in_defaults;
    in_defaults++;
    baker_function_parts(B, node, func, depth + 1, in_defaults == 1);
    in_defaults--;
    return node;
}

// The node of a part of the code, e.g of an argument: its offset. A spread argument, e.g ...values, is a UnaryExpr with the
// op .spread, whose operand is the expression (in_spread)
static int baker_node(TreeBaker *B, AstExpr *expr, int depth, bool in_spread) {
    bool spread = !in_spread && ((expr->head.flags & AST_FLAG_EXPR_IS_SPREADED) || (code_unwrap(expr)->head.flags & AST_FLAG_EXPR_IS_SPREADED));
    expr = code_unwrap(expr);
    int kind = spread ? TK_UNARY : depth > 64 ? TK_EXPR : tree_kind_of(expr);

    // Its text, straight from the file: "...values" of a spread argument, whose operand is "values"
    int length;
    const char *text = code_text_span(expr, &length);
    bool dots = length >= 3 && strncmp(text, "...", 3) == 0;
    if (in_spread && dots) { text += 3; length -= 3; }
    int node = baker_new_node(B, (Ast *)expr, kind, spread && !dots ? NULL : text, length);
    int text_at = tree_layout.offsets[kind][TM_TEXT];
    if (text_at >= 0 && spread && !dots) {
        int64_t with_dots = length + 3;
        int bytes = baker_allocate(B, with_dots, 1);
        memcpy(B->data + bytes, "...", 3);
        memcpy(B->data + bytes + 3, text, length);
        baker_reloc(B, node + text_at, bytes, IR_SOURCE_NONE, NULL);
        memcpy(B->data + node + text_at + 8, &with_dots, 8);
    }

    Type *expr_type = spread ? NULL : expr->type;
    if (expr_type && is_untyped_type(expr_type)) expr_type = solidify_untyped_type(expr_type);
    if (expr_type && expr_type->kind != TYPE_TUPLE && expr_type->kind != TYPE_CODE && expr_type->kind != TYPE_NAME && tree_layout.offsets[kind][TM_TYPE] >= 0) {
        baker_reloc(B, node + tree_layout.offsets[kind][TM_TYPE], -1, IR_SOURCE_TYPE_INFO, expr_type);
    }

    if (!spread) {
        baker_set_int(B, node, kind, TM_IS_KNOWN, code_is_known(expr));
        baker_set_int(B, node, kind, TM_IS_PLACE, code_is_place(expr));
    }

    if (spread) {
        baker_set_int(B, node, kind, TM_OP, tree_layout.unary_ops[2]);   // .spread
        int operand = baker_node(B, expr, depth + 1, true);
        baker_set_node(B, node, kind, TM_OPERAND, operand);
        baker_set_parent(B, operand, node);
        return node;
    }

    switch (kind) {
    case TK_IDENTIFIER: {
        AstLiteral *literal = (AstLiteral *)expr;
        baker_set_string(B, node, kind, TM_NAME, literal->as.value.identifier.name);
        baker_set_int(B, node, kind, TM_PARAMETER, -1);
        AstExpr *constant = baker_constant_of(B, literal);
        if (constant) baker_set_node(B, node, kind, TM_CONSTANT, baker_node(B, constant, depth + 1, false));
        AstIdentifier *declared = literal->as.value.identifier.resolved_identifier;   // A parameter of a function in the tree
        for (int i = 0; declared && i < B->param_idents.count; i++) {
            if (((AstIdentifier **)B->param_idents.items)[i] == declared) baker_set_node(B, node, kind, TM_DECLARATION, ((int *)B->param_nodes.items)[i]);
        }
        break;
    }
    case TK_INT:
        baker_set_int(B, node, kind, TM_VALUE, ((AstLiteral *)expr)->as.value.integer);
        baker_set_int(B, node, kind, TM_BASE, integer_base(expr));
        break;
    case TK_CHAR:  baker_set_int(B, node, kind, TM_VALUE, ((AstLiteral *)expr)->as.value.integer); break;
    case TK_BOOL:  baker_set_int(B, node, kind, TM_VALUE, ((AstLiteral *)expr)->as.value.boolean); break;
    case TK_FLOAT: baker_set_float(B, node, kind, TM_VALUE, ((AstLiteral *)expr)->as.value.floating); break;
    case TK_STRING: {
        AstLiteral *literal = (AstLiteral *)expr;
        baker_set_string(B, node, kind, TM_VALUE, decoded_string_literal(literal->as.value.string.data, literal->as.value.string.length));
        break;
    }
    case TK_ENUM_VALUE: baker_set_string(B, node, kind, TM_NAME, ((AstEnumLiteral *)expr)->identifier->name); break;
    case TK_BINARY: {
        AstBinary *binary = (AstBinary *)expr;
        baker_set_int(B, node, kind, TM_OP, ast_kind_value(tree_layout.binary_operators, tree_operator(binary->operator)));
        baker_part(B, node, kind, TM_LEFT, binary->left, depth);
        baker_part(B, node, kind, TM_RIGHT, binary->right, depth);
        break;
    }
    case TK_UNARY: {
        AstUnary *unary = (AstUnary *)expr;
        baker_set_int(B, node, kind, TM_OP, ast_kind_value(tree_layout.unary_operators, tree_unary_operator(unary)));
        baker_part(B, node, kind, TM_OPERAND, unary->expr, depth);
        break;
    }
    case TK_MEMBER: {
        AstMemberAccess *ma = (AstMemberAccess *)expr;
        baker_part(B, node, kind, TM_OBJECT, ma->left, depth);
        baker_set_string(B, node, kind, TM_NAME, ((AstLiteral *)ma->right)->as.value.identifier.name);
        baker_set_int(B, node, kind, TM_OPTIONAL, (ma->flags & MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN) != 0);
        break;
    }
    case TK_INDEX:
        baker_part(B, node, kind, TM_OBJECT, ((AstArrayAccess *)expr)->left, depth);
        baker_part(B, node, kind, TM_INDEX, ((AstArrayAccess *)expr)->index_expr, depth);
        break;
    case TK_CALL: {
        AstFunctionCall *call = (AstFunctionCall *)expr;
        baker_part(B, node, kind, TM_CALLEE, call->expression, depth);
        baker_set_string(B, node, kind, TM_VARIADIC, code_variadic_name(call));
        baker_set_int(B, node, kind, TM_IS_METHOD_CALL, call->is_method_call);
        baker_set_int(B, node, kind, TM_THROWS, (expr->head.flags & AST_FLAG_THROWS_ON_ERROR) != 0);
        int count = code_argument_count(call);
        int args  = count > 0 ? baker_list_elements(B, count * 8) : -1;
        int names = count > 0 ? baker_list_elements(B, count * 16) : -1;
        int named = count > 0 ? baker_list_elements(B, count) : -1;
        for (int i = 0; i < count; i++) {
            AstArgument *arg = code_argument(call, i);
            int value = baker_node(B, arg->value, depth + 1, false);
            baker_reloc(B, args + i * 8, value, IR_SOURCE_NONE, NULL);
            baker_set_parent(B, value, node);
            baker_cstring(B, names + i * 16, code_argument_name(call, arg));
            B->data[named + i] = arg->ident != NULL;
        }
        baker_list(B, node, kind, TM_ARGS, args, count);
        baker_list(B, node, kind, TM_NAMES, names, count);
        baker_list(B, node, kind, TM_NAMED, named, count);
        if (call->type_args.count > 0) {   // As written, e.g f64 of max<f64>(a, b)
            WrittenType *type_args = malloc(call->type_args.count * sizeof(WrittenType));
            written_type_args(call, type_args, call->type_args.count);
            baker_type_list(B, node, kind, TM_TYPE_ARGS, type_args, call->type_args.count);
            free(type_args);
        }
        if (call->func_defn && !call->is_lambda_call && !call->func_defn->is_lambda) {   // The function it calls, without its body
            baker_set_node(B, node, kind, TM_FUNCTION, baker_callee(B, call->func_defn, depth));
        }
        // A call of a function with attributes: the attribute values, a slice of any, and the node
        int index = baker_call_index(B, call);
        if (index >= 0 && B->call_nodes[index] < 0) {
            B->call_nodes[index] = node;
            int at = tree_layout.offsets[kind][TM_ATTRIBUTES];
            if (at >= 0) {
                int64_t attribute_count = B->calls[index].callee->attributes.count;
                baker_reloc(B, node + at, -1, IR_SOURCE_ATTRIBUTES, B->calls[index].callee);
                memcpy(B->data + node + at + 8, &attribute_count, 8);
            }
        }
        break;
    }
    case TK_CAST:
        baker_part(B, node, kind, TM_VALUE, ((AstCast *)expr)->expr, depth);
        baker_type_part(B, node, kind, TM_TO, written_cast_type((AstCast *)expr));
        baker_set_int(B, node, kind, TM_WITH_OK, ((AstCast *)expr)->with_ok);
        break;
    case TK_RANGE:
        baker_part(B, node, kind, TM_START, ((AstRangeExpr *)expr)->start, depth);
        baker_part(B, node, kind, TM_END, ((AstRangeExpr *)expr)->end, depth);
        baker_set_int(B, node, kind, TM_INCLUSIVE, ((AstRangeExpr *)expr)->inclusive);
        break;
    case TK_IF_EXPR:
        baker_part(B, node, kind, TM_CONDITION, code_child(expr, "condition"), depth);
        baker_part(B, node, kind, TM_THEN, code_child(expr, "then"), depth);
        baker_part(B, node, kind, TM_ELSE, code_child(expr, "else"), depth);
        break;
    case TK_SWITCH_EXPR: {
        AstSwitch *sw = (AstSwitch *)expr;
        baker_part(B, node, kind, TM_SUBJECT, sw->subject, depth);
        baker_set_int(B, node, kind, TM_IS_EXHAUSTIVE, sw->is_exhaustive);
        int count = sw->cases.count;
        int arms  = count > 0 ? baker_list_elements(B, count * 8) : -1;
        for (int i = 0; i < count; i++) {
            AstCase *ast_case = ((AstCase **)sw->cases.items)[i];
            int length;
            const char *text = code_text_span((AstExpr *)ast_case, &length);
            int arm = baker_new_node(B, (Ast *)ast_case, TK_SWITCH_ARM, text, length);
            baker_set_parent(B, arm, node);
            baker_set_int(B, arm, TK_SWITCH_ARM, TM_IS_ELSE, ast_case->is_else);
            baker_parts(B, arm, TK_SWITCH_ARM, TM_VALUES, (AstExpr **)ast_case->values.items, ast_case->values.count, depth + 1);
            baker_part(B, arm, TK_SWITCH_ARM, TM_VALUE, case_arm_value(ast_case), depth + 1);
            baker_reloc(B, arms + i * 8, arm, IR_SOURCE_NONE, NULL);
        }
        baker_list(B, node, kind, TM_ARMS, arms, count);
        break;
    }
    case TK_FUNCTION: {
        AstFunctionDefn *lambda = (AstFunctionDefn *)expr;
        AstExpr *body = short_lambda_body(lambda);
        baker_set_string(B, node, kind, TM_NAME, "");
        baker_set_int(B, node, kind, TM_IS_LAMBDA, 1);
        baker_set_int(B, node, kind, TM_IS_SHORT, lambda->is_short_lambda);
        baker_function_parts(B, node, lambda, depth, true);
        if (body) {
            baker_part(B, node, kind, TM_BODY, body, depth);
        } else if (lambda->body && depth < 64) {
            int block = baker_block(B, lambda->body, depth + 1);
            baker_set_node(B, node, kind, TM_BODY, block);
            baker_set_parent(B, block, node);
        }
        break;
    }
    case TK_STRUCT_LITERAL: {
        AstStructLiteral *literal = (AstStructLiteral *)expr;
        if (literal->explicit_type) baker_type_part(B, node, kind, TM_WRITTEN, written_literal_type(literal));
        int count  = literal->initializers.count;
        int names  = count > 0 ? baker_list_elements(B, count * 16) : -1;
        int values = count > 0 ? baker_list_elements(B, count * 8) : -1;
        for (int i = 0; i < count; i++) {
            AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[i];
            baker_cstring(B, names + i * 16, init->designator ? init->designator->name : init->member ? init->member->name : "");
            int value = baker_node(B, init->value, depth + 1, false);
            baker_reloc(B, values + i * 8, value, IR_SOURCE_NONE, NULL);
            baker_set_parent(B, value, node);
        }
        baker_list(B, node, kind, TM_NAMES, names, count);
        baker_list(B, node, kind, TM_VALUES, values, count);
        break;
    }
    case TK_ARRAY_LITERAL:
        baker_parts(B, node, kind, TM_ELEMENTS, (AstExpr **)((AstArrayLiteral *)expr)->expressions.items, ((AstArrayLiteral *)expr)->expressions.count, depth);
        break;
    case TK_MAP_LITERAL:
        baker_parts(B, node, kind, TM_KEYS, (AstExpr **)((AstArrayLiteral *)expr)->keys.items, ((AstArrayLiteral *)expr)->keys.count, depth);
        baker_parts(B, node, kind, TM_VALUES, (AstExpr **)((AstArrayLiteral *)expr)->expressions.items, ((AstArrayLiteral *)expr)->expressions.count, depth);
        break;
    case TK_EVAL: baker_part(B, node, kind, TM_VALUE, eval_value((AstRun *)expr), depth); break;
    case TK_SIZEOF:     baker_type_part(B, node, kind, TM_OF, written_type_of(expr, ((AstSizeof *)expr)->type)); break;
    case TK_TYPE_VALUE: baker_type_part(B, node, kind, TM_OF, written_type_of(expr, ((AstTypeValue *)expr)->type)); break;
    case TK_INSERT:
        baker_part(B, node, kind, TM_CODE, ((AstInsert *)expr)->text, depth);
        baker_part(B, node, kind, TM_INSERTED, ((AstInsert *)expr)->head.replacement, depth);
        break;
    default:
        break;
    }
    return node;
}

static int baker_block(TreeBaker *B, AstBlock *block, int depth);

// A node of the kind for the Ast, with its text: its offset
static int baker_text_node(TreeBaker *B, Ast *ast, int kind) {
    AstFile *file = ast->file;
    int start = ast->start.input_idx, end = ast->end.input_idx;
    bool has_text = file && file->text && end > start;
    return baker_new_node(B, ast, kind, has_text ? file->text + start : NULL, has_text ? end - start : 0);
}

// A statement: an expression as its node, a block as a Block, and else a Statement with its parts, e.g the condition
// and the blocks of an if
static int baker_statement(TreeBaker *B, Ast *stmt, int depth) {
    if (stmt->kind == AST_BLOCK)     return baker_block(B, (AstBlock *)stmt, depth);
    if (stmt->kind == AST_EXPR_STMT) return baker_node(B, ((AstExprStmt *)stmt)->expr, depth, false);
    int node = baker_text_node(B, stmt, TK_STATEMENT);
    if (depth > 64) return node;

    Ast *parts[64];
    int  count = 0;
#define PART(p) do { Ast *part_ = (Ast *)(p); if (part_ && count < 64) parts[count++] = part_; } while (0)
    switch (stmt->kind) {
    case AST_DECLARATION: {
        AstDeclaration *decl = (AstDeclaration *)stmt;
        for (int i = 0; i < decl->values.count; i++) PART(((AstExpr **)decl->values.items)[i]);
        break;
    }
    case AST_ASSIGNMENT: PART(((AstAssignment *)stmt)->lhs); PART(((AstAssignment *)stmt)->expr); break;
    case AST_RETURN: {
        AstReturn *ret = (AstReturn *)stmt;
        for (int i = 0; i < ret->values.count; i++) PART(((AstExpr **)ret->values.items)[i]);
        break;
    }
    case AST_IF: {
        AstIf *ast_if = (AstIf *)stmt;
        if (ast_if->is_known) { PART(ast_if->known_block); break; }   // Only the block that runs is checked
        PART(ast_if->condition);
        PART(ast_if->then_block);
        for (int i = 0; i < ast_if->else_ifs.count; i++) PART(((AstIf **)ast_if->else_ifs.items)[i]);
        PART(ast_if->else_block);
        break;
    }
    case AST_WHILE: PART(((AstWhile *)stmt)->condition); PART(((AstWhile *)stmt)->body); break;
    case AST_FOR: {
        AstFor *ast_for = (AstFor *)stmt;
        if (ast_for->unrolled) { PART(ast_for->unrolled); break; }   // A loop over the arguments of a known call
        PART(ast_for->iterable);
        PART(ast_for->body);
        break;
    }
    case AST_DEFER: PART(((AstDefer *)stmt)->statement); break;
    case AST_SWITCH: {
        AstSwitch *ast_switch = (AstSwitch *)stmt;
        PART(ast_switch->subject);
        for (int i = 0; i < ast_switch->cases.count; i++) PART(((AstCase **)ast_switch->cases.items)[i]->block);
        break;
    }
    default: break;
    }
#undef PART
    int elements = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        bool is_statement = parts[i]->kind == AST_BLOCK || parts[i]->kind == AST_IF;
        int part = is_statement ? baker_statement(B, parts[i], depth + 1) : baker_node(B, (AstExpr *)parts[i], depth + 1, false);
        baker_reloc(B, elements + i * 8, part, IR_SOURCE_NONE, NULL);
        baker_set_parent(B, part, node);
    }
    baker_list(B, node, TK_STATEMENT, TM_PARTS, elements, count);
    return node;
}

static int baker_block(TreeBaker *B, AstBlock *block, int depth) {
    int node  = baker_text_node(B, (Ast *)block, TK_BLOCK);
    int count = block->statements.count;
    int elements = count > 0 ? baker_list_elements(B, count * 8) : -1;
    for (int i = 0; i < count; i++) {
        int statement = baker_statement(B, ((Ast **)block->statements.items)[i], depth + 1);
        baker_reloc(B, elements + i * 8, statement, IR_SOURCE_NONE, NULL);
        baker_set_parent(B, statement, node);
    }
    baker_list(B, node, TK_BLOCK, TM_STATEMENTS, elements, count);
    return node;
}

// The function, at the offset 0: its name, parameters, body and the calls of functions with attributes in it. A call
// that isn't in the tree of its body, e.g in an expression that has no node of its own, is a node of its own
static void baker_function(TreeBaker *B, AstFunctionDefn *func) {
    int node = baker_text_node(B, (Ast *)func, TK_FUNCTION);
    if (func->head.type && func->head.type->kind == TYPE_FUNCTION && tree_layout.offsets[TK_FUNCTION][TM_TYPE] >= 0) {
        baker_reloc(B, node + tree_layout.offsets[TK_FUNCTION][TM_TYPE], -1, IR_SOURCE_TYPE_INFO, func->head.type);
    }
    baker_set_string(B, node, TK_FUNCTION, TM_NAME, func->is_lambda || !func->identifier ? "" : func->identifier->name);
    baker_set_int(B, node, TK_FUNCTION, TM_IS_LAMBDA, func->is_lambda);
    baker_function_parts(B, node, func, 0, true);
    if (func->body) {
        int body = baker_block(B, func->body, 0);
        baker_set_node(B, node, TK_FUNCTION, TM_BODY, body);
        baker_set_parent(B, body, node);
    }

    for (int i = 0; i < B->call_count; i++) {
        if (B->call_nodes[i] < 0) baker_node(B, (AstExpr *)B->calls[i].call, 0, false);
    }
    int calls = baker_list_elements(B, B->call_count * 8);
    for (int i = 0; i < B->call_count; i++) baker_reloc(B, calls + i * 8, B->call_nodes[i], IR_SOURCE_NONE, NULL);
    baker_list(B, node, TK_FUNCTION, TM_CALLS, calls, B->call_count);
}

// Finds what trees are made of (tree_layout), once. False when it can't be found yet, e.g ast.sd isn't checked
static bool find_tree_layout(Typer *typer, Ast *at) {
    Parser *parser = typer->parser;
    TreeLayout layout = {0};
    AstIdentifier *runner = find_identifier_in_scope(parser->compiler_file->scope, "functionChecked");
    if (!runner || !runner->type || runner->type->kind != TYPE_FUNCTION) return false;
    layout.runner = ((TypeFunction *)runner->type)->node;
    for (int i = 0; i < TK_COUNT; i++) {
        Type *type = ast_type(typer, (char *)tree_struct_names[i], at);
        if (!type || type->kind != TYPE_STRUCT) return false;
        layout.types[i] = (TypeStruct *)type;
        for (int m = 0; m < TM_COUNT; m++) {
            AstIdentifier *member;
            layout.offsets[i][m] = tree_member_offset(layout.types[i], tree_member_names[m], &member);
            int size = member && member->type ? member->type->size : 8;
            layout.sizes[i][m]   = size > 8 ? 8 : size;
        }
    }
    Type *kinds = ast_type(typer, "AstKind", at);
    if (!kinds || kinds->kind != TYPE_ENUM) return false;
    for (int i = 0; i < TK_COUNT; i++) layout.kinds[i] = ast_kind_value((TypeEnum *)kinds, tree_kind_names[i]);
    Type *location = ast_type(typer, "Location", at), *position = ast_type(typer, "Position", at);
    if (!location || location->kind != TYPE_STRUCT || !position || position->kind != TYPE_STRUCT) return false;
    AstIdentifier *loc_start = tree_member((TypeStruct *)location, "start"), *loc_end = tree_member((TypeStruct *)location, "end");
    AstIdentifier *line = tree_member((TypeStruct *)position, "line"), *column = tree_member((TypeStruct *)position, "column");
    AstIdentifier *index = tree_member((TypeStruct *)position, "index");
    if (!loc_start || !loc_end || !line || !column || !index) return false;
    layout.location_start  = loc_start->member_offset;
    layout.location_end    = loc_end->member_offset;
    layout.position_line   = line->member_offset;
    layout.position_column = column->member_offset;
    layout.position_index  = index->member_offset;
    layout.position_size   = line->type ? line->type->size : 8;
    AstIdentifier *loc_file = tree_member((TypeStruct *)location, "file");
    Type *file = ast_type(typer, "File", at);
    if (!loc_file || !file || file->kind != TYPE_STRUCT) return false;
    layout.location_file = loc_file->member_offset;
    layout.file = (TypeStruct *)file;
    AstIdentifier *path = tree_member(layout.file, "path"), *text = tree_member(layout.file, "text"), *ns = tree_member(layout.file, "namespace");
    AstIdentifier *generated = tree_member(layout.file, "generated"), *standard = tree_member(layout.file, "standard");
    if (!path || !text || !ns || !generated || !standard) return false;
    layout.file_path      = path->member_offset;
    layout.file_text      = text->member_offset;
    layout.file_namespace = ns->member_offset;
    layout.file_generated = generated->member_offset;
    layout.file_standard  = standard->member_offset;
    Type *binary_operators = ast_type(typer, "BinaryOperator", at), *unary_operators = ast_type(typer, "UnaryOperator", at);
    if (!binary_operators || binary_operators->kind != TYPE_ENUM || !unary_operators || unary_operators->kind != TYPE_ENUM) return false;
    layout.binary_operators = (TypeEnum *)binary_operators;
    layout.unary_operators  = (TypeEnum *)unary_operators;
    const char *unary_names[3] = { "not", "negate", "spread" };   // unary_ops
    for (int i = 0; i < 3; i++) layout.unary_ops[i] = ast_kind_value(layout.unary_operators, unary_names[i]);
    // The layout of a list, [..]T, from the member args: data, count, capacity and allocator
    AstIdentifier *args_member = tree_member(layout.types[TK_CALL], "args");
    Type *list_type = args_member ? args_member->type : NULL;
    if (list_type && list_type->kind == TYPE_ARRAY) list_type = (Type *)((TypeArray *)list_type)->struct_defn;
    if (!list_type || list_type->kind != TYPE_STRUCT) return false;
    TypeStruct *list = (TypeStruct *)list_type;
    AstIdentifier *data = tree_member(list, "data"), *count = tree_member(list, "count");
    AstIdentifier *capacity = tree_member(list, "capacity"), *allocator = tree_member(list, "allocator");
    if (!data || !count || !capacity || !allocator) return false;
    layout.list_data      = data->member_offset;
    layout.list_count     = count->member_offset;
    layout.list_capacity  = capacity->member_offset;
    layout.list_allocator = allocator->member_offset;
    layout.parser = parser;
    tree_layout = layout;
    return true;
}

// Gives the function to compiler.functionChecked, with its calls of functions with attributes
static void run_checks_of_function(Typer *typer, AstFunctionDefn *func, AttributedCall *calls, int call_count) {
    // The buffers of the baker are kept for the next function
    static TreeBaker kept;
    TreeBaker B = kept;
    B.typer = typer;
    B.size  = 0;
    B.relocs.count = 0;
    if (B.allocators.items) {
        B.allocators.count = B.node_offsets.count = B.node_asts.count = 0;
        B.file_asts.count = B.file_nodes.count = B.param_idents.count = B.param_nodes.count = B.callee_defns.count = B.callee_nodes.count = 0;
    } else {
        B.allocators   = da_init(8, sizeof(int));
        B.node_offsets = da_init(8, sizeof(int));
        B.node_asts    = da_init(8, sizeof(Ast *));
        B.file_asts    = da_init(4, sizeof(AstFile *));
        B.file_nodes   = da_init(4, sizeof(int));
        B.param_idents = da_init(8, sizeof(AstIdentifier *));
        B.param_nodes  = da_init(8, sizeof(int));
        B.callee_defns = da_init(8, sizeof(AstFunctionDefn *));
        B.callee_nodes = da_init(8, sizeof(int));
    }
    B.calls      = calls;
    B.call_count = call_count;
    B.call_nodes = malloc(call_count * sizeof(int));
    B.call_table_size = 16;
    while (B.call_table_size < call_count * 2) B.call_table_size *= 2;
    B.call_table = calloc(B.call_table_size, sizeof(int));
    for (int i = 0; i < call_count; i++) {
        B.call_nodes[i] = -1;
        uintptr_t mask = B.call_table_size - 1, at = ((uintptr_t) calls[i].call >> 4) & mask;
        while (B.call_table[at]) at = (at + 1) & mask;
        B.call_table[at] = i + 1;
    }

    baker_function(&B, func);   // At the offset 0
    run_function_checked(typer->parser, tree_layout.runner, ensure_checked_for_run, typer, B.data, B.size, B.relocs.items, B.relocs.count,
                         (int *)B.allocators.items, B.allocators.count, (int *)B.node_offsets.items, (Ast **)B.node_asts.items,
                         B.node_offsets.count, (Ast *)func);
    free(B.call_nodes);
    free(B.call_table);
    B.calls = NULL; B.call_nodes = NULL; B.call_table = NULL;
    kept = B;
}

// The function is checked: if it calls functions with attributes (from 'start' of attributed_calls on), it is given to
// compiler.functionChecked. One that is checked while the checks of another run, e.g a function that a check calls,
// waits until they are done
static void function_checked(Typer *typer, AstFunctionDefn *func, int start) {
    static bool running;
    static IrArray(struct { AstFunctionDefn *func; AttributedCall *calls; int count; }) waiting;
    int count = attributed_calls.count - start;
    if (count <= 0) return;
    if (tree_layout.parser != typer->parser && !find_tree_layout(typer, (Ast *)func)) return;
    AttributedCall *calls = malloc(count * sizeof(AttributedCall));
    memcpy(calls, attributed_calls.items + start, count * sizeof(AttributedCall));
    typeof(*waiting.items) entry = { func, calls, count };
    ir_array_push(waiting, entry);
    if (running) return;
    running = true;
    for (int i = 0; i < waiting.count; i++) {
        run_checks_of_function(typer, waiting.items[i].func, waiting.items[i].calls, waiting.items[i].count);
        free(waiting.items[i].calls);
    }
    waiting.count = 0;
    running = false;
}

Type *check_function_call(Typer *typer, AstFunctionCall *call) {
    if (typer->enclosing_function == NULL) {
        if (typer->checking_member_default) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(call), "The default value of a struct member cannot call a function yet");
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Use a constant, a literal or an expression of those");
            return NULL;
        }
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(call), "Function calls are not allowed at top-level yet");
        return NULL;
    }

    if (call->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) {
        return call->head.type;
    }

    // a?.m(x)
    if (call->expression->head.kind == AST_MEMBER_ACCESS && (((AstMemberAccess *)call->expression)->flags & MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN)) {
        return check_optional_chain(typer, (AstExpr *)call, (AstMemberAccess *)call->expression);
    }

    // A qualified function e.g math.sin(x) is called like any other function
    if (call->expression->head.kind == AST_MEMBER_ACCESS) {
        bool failed = false;
        AstIdentifier *qualified = resolve_qualified_name(typer, call->expression, &failed);
        if (failed) return NULL;
        if (qualified) call->expression = (AstExpr *)make_resolved_identifier_literal(typer, qualified, (Ast *)call->expression);
    }

    // Color.from(n): the value of the enum with the number, or empty. It is the call enumFromNumber<Color>(n) of the prelude
    if (call->expression->head.kind == AST_MEMBER_ACCESS && !rewrite_enum_static_call(typer, call)) return NULL;

    // x.hash() of a struct without a method hash: made of the hashes of its members
    if (call->expression->head.kind == AST_MEMBER_ACCESS) {
        bool handled = false;
        Type *hashed = default_struct_hash(typer, call, &handled);
        if (handled) return hashed;
    }

    typer->checking_callee = is_literal_identifier(call->expression);
    Type *expr_type = check_expression(typer, call->expression, NULL);
    typer->checking_callee = false;
    if (!expr_type) return NULL;

    if (call->expression->type->kind != TYPE_FUNCTION) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(call->expression), "Expression is not a callable function. Type of expression is %s", type_to_str(call->expression->type));
        return NULL;
    }

    AstFunctionDefn *func_defn = ((TypeFunction *)call->expression->type)->node;

    call->func_defn = func_defn;

    // Handle member calls
    if (call->expression->head.kind == AST_MEMBER_ACCESS) {
        AstMemberAccess *ma = (AstMemberAccess *)call->expression;

        if (func_defn->is_method) {
            // We are indeed a method call
            call->is_method_call = true;

            if (func_defn->identifier) {
                if (!report_if_not_visible(typer, func_defn->identifier, (Ast *)ma->right)) return NULL;
                if (!report_if_extension_not_seen(typer, func_defn, (Ast *)ma->right)) return NULL;
                report_if_deprecated(typer, func_defn->identifier, (Ast *)ma->right);
            }

            // A method that can change its receiver, called on an element of a collection e.g groups["a"].add(1), changes the element
            // in the collection. So the element is a place (indexRef), not a copy of it (index)
            if (ma->left->head.kind == AST_ARRAY_ACCESS && ma->left->replacement && method_can_change_receiver(func_defn)) {
                AstArrayAccess *element = (AstArrayAccess *)ma->left;
                if (element->head.replacement->head.kind == AST_FUNCTION_CALL) {
                    Type *collection = element->left->type;
                    if (!check_collection_index(typer, element, (TypeStruct *)collection, true)) return NULL;
                    element->head.type = element->head.replacement->type;
                }
            }

            // self itself, or a place inside it. A pointer stored inside self, e.g self.conn.query(), points elsewhere, as
            // read-only self is shallow
            AstFunctionDefn *readonly = readonly_self_method(typer, ma->left);
            if (!readonly && (ma->left->type == NULL || ma->left->type->kind != TYPE_POINTER)) {
                readonly = readonly_self_place(typer, ma->left);
            }
            if (readonly && method_can_change_receiver(func_defn)) {
                StringBuilder sb = sb_init(32);
                sb_append(&sb, "call the method '%s', which can change its receiver, on", func_defn->identifier->name);
                report_readonly_self(typer, (Ast *)ma, readonly, sb_to_string(&sb), ma->left);
                return NULL;
            }

            // Rewrite the method call into a plain function call, with the 0'th
            // argument being the left-hand side of the member access
            // e.g
            // `foo.bar(x)` -> `bar(foo, x)`
            bool ok = rewrite_as_method_call(typer, call, ma);
            if (!ok) return NULL;
        }
        else {
            // No, just a regular member call
            call->is_member_call = true;
        }
    }

    // if (call->is_member_call) {
    //     assert(call->belongs_to_struct);

    //     AstIdentifier *func_member = get_struct_member(call->belongs_to_struct, call->identifer->name);
    //     if (!func_member) {
    //         report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(call->identifer), "Undefined member function '%s'", text_bold(call->identifer->name));
    //         return NULL;
    //     }

    //     func_ident = func_member;
    // }
    // else if (call->is_method_call) {
    //     assert(call->belongs_to_struct);

    //     AstIdentifier *method = get_struct_method(call->belongs_to_struct, call->identifer->name);
    //     if (!method) {
    //         report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(call->identifer), "Undefined method '%s'", text_bold(call->identifer->name));
    //         return NULL;
    //     }

    //     func_ident = method;
    // } else {
    //     // Look in the current local scope
    //     func_ident = lookup_from_scope(typer->parser, typer->current_scope, call->identifer->name);

    //     if (func_ident == NULL) {
    //         report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(call->identifer), "Undefined function '%s'", text_bold(call->identifer->name));
    //         return NULL;
    //     }

    //     if (!is_non_constant_identifier_found_inside_current_function(typer, func_ident)) {
    //         report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(call->identifer), "Undefined function '%s'", text_bold(call->identifer->name));
    //         return NULL;
    //     }
    // }

    // if (func_ident->decl && !(func_ident->decl->head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
    //     report_error_ast(typer->parser, LABEL_ERROR, (Ast *) func_ident, "Illegal shadowing. Declaration of %s shadows the name of function %s(...)", func_ident->name, func_ident->name);
    //     report_error_ast(typer->parser, LABEL_HINT, (Ast *) func_ident, "Use a name other than %s to declare the identifier", func_ident->name);
    //     return NULL;
    // }


    // A function with Code parameters is copied for the call and put in here
    if (func_defn->has_code_params && func_defn->generic_function == NULL) return check_code_call(typer, call, func_defn);

    // compiler.error, warning, info and hint in a copy of a function with Code parameters are reported while compiling
    if (is_compiler_report(typer, func_defn) && is_in_code_copy(typer)) return check_compiler_report(typer, call, func_defn);

    if (call->type_args.count > 0 && !is_generic_function(func_defn)) {
        const char *name = func_defn->identifier ? func_defn->identifier->name : "The function";
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)((Type **)call->type_args.items)[0], "'%s' is not generic, so it takes no type arguments", name);
        return NULL;
    }

    if (is_generic_function(func_defn)) {
        AstFunctionDefn *instance = instantiate_generic_function_call(typer, call, func_defn);
        if (!instance) return NULL;

        func_defn              = instance;
        call->func_defn        = instance;
        call->expression->type = instance->head.type;
    }

    // Make sure that the function definition is fully resolved
    if (!(func_defn->head.head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
        // The function is checked with a stack of enclosing functions of its own, and the caller gets its own stack back.
        // (The fresh stack used to go to the saved state, so the caller lost its enclosing functions)
        Typer temp = *typer;
        typer->enclosing_function_stack = da_init(2, sizeof(AstFunctionDefn *));

        Type *ok = check_function_defn(typer, func_defn);
        if (!ok) return NULL;

        typer_restore_state(typer, temp);
    }

    // @Cleanup: Set a bool in the parser and just set a flag on the function call node
    bool has_spreaded_vararg = false;
    int spreaded_arg_index     = -1;
    for (int i = 0; i < call->arguments.count; i++) {
        AstArgument *arg   = ((AstArgument **)(call->arguments.items))[i];
        if (arg->value->head.kind == AST_UNARY && ((AstUnary *)arg->value)->operator == OP_SPREAD) {
            has_spreaded_vararg = true;
            spreaded_arg_index = i;
        }
    }

    //
    // Resolve argument positions
    //
    for (int arg_index = 0; arg_index < call->arguments.count; arg_index++) {
        AstArgument *arg = ((AstArgument **)call->arguments.items)[arg_index];

        // Non-positional arguments
        if (!arg->ident) {
            if (func_defn->is_variadic && arg_index >= func_defn->variadic_parameter_index) {
                arg->param_index = func_defn->variadic_parameter_index;
                arg->is_vararg = true;
                arg->vararg_index = arg_index;
            } else {
                if (arg_index >= func_defn->parameters.count) {
                    int skip   = call->is_method_call ? 1 : 0; // self is not written as an argument
                    char *name = func_defn->identifier ? func_defn->identifier->name : "function";
                    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arg, "Too many arguments to '%s': wanted %d, got %d", name, func_defn->parameters.count - skip, call->arguments.count - skip);
                    if (func_defn->identifier) report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(func_defn->identifier), "Here is the definition of '%s'", name);
                    return NULL;
                }
                arg->param_index = arg_index;
            }
            continue;
        }

        // Positional arguments
        bool matched_parameter = false;
        for (int param_index = 0; param_index < func_defn->parameters.count; param_index++) {
            AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[param_index];
            
            if (strcmp(arg->ident->name, param->name) == 0) {
                index_identifier_use((Ast *)arg->ident, param);

                for (int k = 0; k < arg_index; k++) {
                    AstArgument *prev_arg = ((AstArgument **)call->arguments.items)[k];
                    if (!prev_arg->ident) continue;
                    if (prev_arg->param_index == param_index) {
                        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arg, "Positional argument '%s' is specified twice", arg->ident->name);
                        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)prev_arg, "Here is the first occurence");
                        return NULL;
                    }
                }

                if (param_index < arg_index) {
                    if (func_defn->is_variadic) {
                        // Skip the check
                    } else {
                        AstArgument *prev_arg = ((AstArgument **)call->arguments.items)[param_index];
                        if (!prev_arg->ident) {
                            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arg, "Positional argument '%s' is already given", arg->ident->name);
                            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)prev_arg, "Here");
                            return NULL;
                        }
                    }
                }

                arg->param_index = param_index;
                matched_parameter = true;
                break;
            }
        }
        if (!matched_parameter) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)arg->ident, "Unknown argument '%s'", arg->ident->name);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(func_defn->identifier), "Here is the definition of %s", func_defn->identifier->name);
            return NULL;
        }
    }

    //
    // Check that all the required parameters are given
    //
    for (int i = 0; i < func_defn->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[i];

        // Skip default values
        if (param->value) continue;

        // Skip variadic arguments which is optional
        if (func_defn->is_variadic && i >= func_defn->variadic_parameter_index) continue;

        bool is_given = false;
        for (int j = 0; j < call->arguments.count; j++) {
            AstArgument *arg = ((AstArgument **)(call->arguments.items))[j];
            if (arg->param_index == i) {
                is_given = true;
                break;
            }
        }

        if (!is_given) {
            report_error_token(typer->parser, LABEL_ERROR, call->paren_start_token, "Missing required parameter '%s' of type %s", param->name, text_bold(type_to_str(param->type)));
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)param->decl, "", param->name);
            return NULL;
        }
    }

    //
    // Fillout default parameter values if any
    //
    if (func_defn->has_default_parameters) {
        for (int param_index = 0; param_index < func_defn->parameters.count; param_index++) {
            AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[param_index];

            // Skip required parameters
            if (!param->value) continue;


            bool add_default_arg = false;

            if (!func_defn->is_variadic) {

                // Search for an argument that is providing this default value
                add_default_arg = true;

                for (int j = 0; j < call->arguments.count; j++) {
                    AstArgument *arg = ((AstArgument **)call->arguments.items)[j];
                    if (arg->param_index == param_index) {
                        add_default_arg = false;
                        break;
                    }
                }
            } else {

                if (!call->has_positional_arguments) {
                    // If we haven't provided any positional arguments then we know that we haven't provided any
                    // default arguments
                    add_default_arg = true;
                } else {

                    // Search for a positional argument after the varargs that is providing the default value
                    add_default_arg = true;

                    for (int j = call->first_positional_argument_index; j < call->arguments.count; j++) {
                        AstArgument *arg = ((AstArgument **)call->arguments.items)[j];
                        if (arg->param_index == param_index) {
                            add_default_arg = false;
                            break;
                        }
                    }
                }
            }

            if (add_default_arg) {
                AstArgument *default_arg = ast_allocate(typer->parser, sizeof(AstArgument));
                default_arg->head.kind   = AST_ARGUMENT;
                default_arg->head.file   = call->head.head.file;
                default_arg->head.start  = call->head.head.end;
                default_arg->head.end    = call->head.head.end;
                default_arg->value       = param->value;
                default_arg->param_index = param_index;
                default_arg->is_default  = true;
                
                da_append(&call->arguments, default_arg);
            }
            
        }
    }

    // Sort the argument list if it has any positional arguments
    if (call->has_positional_arguments) {
        qsort(call->arguments.items, call->arguments.count, sizeof(AstArgument *), compare_argument_index);
    }

    //
    // Typecheck the arguments against the parameter list
    //
    if (func_defn->is_variadic) {

        // Typecheck the arguments up until the varargs arg begins
        AstIdentifier *var_param = ((AstIdentifier **)func_defn->parameters.items)[func_defn->variadic_parameter_index];
        assert(var_param->type->kind == TYPE_VARIADIC);
        TypeVariadic *vararg_type = (TypeVariadic *) var_param->type;

        for (int i = 0; i < call->arguments.count; i++) {
            AstArgument   *arg = ((AstArgument **)(call->arguments.items))[i];
            AstIdentifier *param = ((AstIdentifier **)(func_defn->parameters.items))[arg->param_index];

            Type *wanted_type = param->type;

            // A vararg is checked against the type of the variadic so that untyped literals take that type e.g 100 in f(a, 100)
            Type *ctx_type = wanted_type;
            bool  is_spread = arg->value->head.kind == AST_UNARY && ((AstUnary *)arg->value)->operator == OP_SPREAD;
            if (wanted_type->kind == TYPE_VARIADIC && !is_spread) {
                ctx_type = ((TypeVariadic *)wanted_type)->type;
            }

            Type *given_type = check_expression(typer, arg->value, ctx_type);
            if (!given_type) return NULL;

            if (!types_are_equal(given_type, ctx_type) && ctx_type->kind != TYPE_ANY) {
                AstExpr *slice = collection_as_slice(typer, arg->value, ctx_type);
                if (slice) {
                    arg->value = slice;
                    given_type = slice->type;
                }
            }

            if (wanted_type->kind == TYPE_VARIADIC) {
                // Unwrap the variadic to match against its type
                wanted_type = ((TypeVariadic *)wanted_type)->type;
            }
            
            // Match a spreaded vararg or slice against their inner type
            if (arg->value->head.flags & AST_FLAG_EXPR_IS_SPREADED) {
                if (arg->value->type->kind == TYPE_VARIADIC) {
                    TypeVariadic *variadic = (TypeVariadic *) arg->value->type;
                    given_type = variadic->type;
                } else if (arg->value->type->kind == TYPE_ARRAY) {
                    TypeArray *array = (TypeArray *) arg->value->type;
                    given_type = array->elem_type;
                }
            }

            if (arg->value->type->kind != TYPE_ANY && wanted_type->kind == TYPE_ANY) {
                if (!func_defn->is_extern) {
                    if (arg->value->type->kind != TYPE_VARIADIC) {
                        if (arg->value->type->kind == TYPE_ARRAY && ((TypeArray *)arg->value->type)->elem_type->kind == TYPE_ANY) {
                            // @Incomplete: This should probably check for nested arrays too
                            // Skip
                        } else {
                            AstCast *any_cast = generate_cast_to_any(typer, arg->value);
                            if (!any_cast) return NULL;
                            arg->value = (AstExpr *) any_cast;
                            given_type = any_cast->cast_to;
                        }
                    }
                } else {
                    // Let the given type be coerced into the type any
                    given_type = wanted_type;
                }
            }

            if (!types_fit_either_way(wanted_type, given_type)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(arg), "Type mismatch. Wanted type %s, got type %s", text_bold(type_to_str(wanted_type)), text_bold(type_to_str(given_type)));
                explain_interface_mismatch(typer, wanted_type, given_type, arg->value);
                hint_optional_unwrap(typer, wanted_type, given_type);
                hint_error_embed(typer, wanted_type, given_type);
                hint_c_string(typer, wanted_type, given_type);
                if (given_type->kind == TYPE_VARIADIC && ((TypeVariadic *)given_type)->type->kind == wanted_type->kind) {
                    report_error_ast(typer->parser, LABEL_HINT, (Ast *)(arg), "Use ... to spread the variadic argument into the parameter");
                }
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(param->decl), "Here is the definition of '%s'", param->name);
                return NULL;
            }
        }

        if (!func_defn->is_extern) {
            if (has_spreaded_vararg) {
                // Use the provided slice or variadic as the underlying slice
                AstArgument *spreaded_arg = ((AstArgument **)call->arguments.items)[spreaded_arg_index];

                if (spreaded_arg->value->type->kind != TYPE_ARRAY && spreaded_arg->value->type->kind != TYPE_VARIADIC) {
                    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)spreaded_arg->value, "Compiler Error: Expected spreaded argument to be of type slice, variadic or any. Got type %s", type_to_str(spreaded_arg->value->type));
                    return NULL;
                }

                if (spreaded_arg->value->type->kind == TYPE_VARIADIC) {
                    TypeArray *slice_type = generate_slice_of(typer->parser, vararg_type->type);    
                    spreaded_arg->value->type = (Type *)slice_type;
                }

                // Build up the lowered argument list
                call->lowered_arguments = da_init(func_defn->variadic_parameter_index + 1, sizeof(AstExpr *));
    
                // Add the user arguments
                for (int i = 0; i < call->arguments.count; i++) {
                    AstArgument *arg = ((AstArgument **)call->arguments.items)[i];
                    da_append(&call->lowered_arguments, arg->value);
                }
            } else {
                // Generate a slice argument to hold the variadic arguments
                TypeArray *slice_type = generate_slice_of(typer->parser, vararg_type->type);
                
                AstArrayLiteral *slice = ast_allocate(typer->parser, sizeof(AstArrayLiteral));
                slice->head.head.kind = AST_ARRAY_LITERAL;
                slice->head.head.flags = AST_FLAG_COMPILER_GENERATED;
                slice->head.type = (Type *)slice_type;
                slice->expressions = da_init(2, sizeof(AstExpr *));

                for (int i = 0; i < call->arguments.count; i++) {
                    AstArgument *arg = ((AstArgument **)call->arguments.items)[i];
                    if (!arg->is_vararg) continue;

                    if (arg->value->type->kind != TYPE_ANY && vararg_type->type->kind == TYPE_ANY) {
                        AstCast *any_cast = generate_cast_to_any(typer, arg->value);
                        if (!any_cast) return NULL;
                        arg->value = (AstExpr *) any_cast;
                    }

                    da_append(&slice->expressions, arg->value);
                    
                    // Reserve space for the caller to allocate each variadic argument
                    reserve_temporary_storage(typer->enclosing_function, arg->value->type->size);
                }

                // Reserve space for the underlying array holding the arguments
                // reserve_local_storage(typer->enclosing_function, arg->value->type->size);

                slice_type->count = slice->expressions.count;

                // Build up the lowered argument list
                call->lowered_arguments = da_init(func_defn->parameters.count, sizeof(AstExpr *));
    
                // Add the user arguments
                bool added_slice = false;
                for (int i = 0; i < call->arguments.count; i++) {
                    AstArgument *arg = ((AstArgument **)call->arguments.items)[i];

                    // Add the variadic slice argument
                    if (i == func_defn->variadic_parameter_index) {
                        da_append(&call->lowered_arguments, slice);
                        added_slice = true;

                        // There used to be a continue here, but that causes any default arguments not to be included
                        // continue;
                    }

                    // Skip over varargs
                    if (arg->is_vararg) continue;

                    da_append(&call->lowered_arguments, arg->value);
                }
                // No arguments for the variadic parameter, and it is the last one: it gets an empty slice
                if (!added_slice) da_append(&call->lowered_arguments, slice);
            }
        } else {
            // Build up the lowered argument list
            call->lowered_arguments = da_init(func_defn->variadic_parameter_index + 1, sizeof(AstExpr *));

            // Add all the arguments and mark the variadic arguments
            for (int i = 0; i < call->arguments.count; i++) {
                AstArgument *arg = ((AstArgument **)call->arguments.items)[i];
                if (i >= func_defn->variadic_parameter_index) {
                    arg->value->head.flags |= AST_FLAG_IS_C_VARARG;
                }

                da_append(&call->lowered_arguments, arg->value);
            }
        }

    } 
    else {
        // Non-variadic

        call->lowered_arguments = da_init(call->arguments.count, sizeof(AstExpr *));

        for (int i = 0; i < call->arguments.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)(func_defn->parameters.items))[i];

            AstArgument *arg = ((AstArgument **)(call->arguments.items))[i];
            Type *resolved = check_expression(typer, arg->value, param->type);
            if (!resolved) return NULL;

            // An error type of its own is a kind, e.g err.is(QueryError) or errors.make("...", kind: QueryError)
            AstExpr *kind = error_kind_of_type_name(typer, arg->value, param->type);
            if (kind) {
                arg->value = kind;
                if (!check_expression(typer, arg->value, param->type)) return NULL;
            }

            if (!types_are_equal(arg->value->type, param->type)) {
                AstExpr *slice = collection_as_slice(typer, arg->value, param->type); // e.g passing a [..]int where a []int is wanted
                if (slice) arg->value = slice;
            }

            if (!func_defn->is_extern && arg->value->type->kind != TYPE_ANY && param->type->kind == TYPE_ANY) {
                AstCast *any_cast = generate_cast_to_any(typer, arg->value);
                if (!any_cast) return NULL;
                arg->value = (AstExpr *) any_cast;
            }

            // @Incomplete: Arguments are allowed to both widen (i32 to i64) and narrow (i64 to i32), as existing code depends on narrowing
            if (!types_fit_either_way(param->type, arg->value->type)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(arg), "Type mismatch. Wanted type %s, got type %s", text_bold(type_to_str(param->type)), text_bold(type_to_str(arg->value->type)));
                explain_interface_mismatch(typer, param->type, arg->value->type, arg->value);
                hint_optional_unwrap(typer, param->type, arg->value->type);
                hint_error_embed(typer, param->type, arg->value->type);
                hint_c_string(typer, param->type, arg->value->type);
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(param->decl), "Here is the definition of '%s'", param->name);
                return NULL;
            }

            da_append(&call->lowered_arguments, arg->value);
        }
    }
    

    record_attributed_call(typer, call, func_defn);

    // A read-only self cannot be passed where a pointer is wanted, as it could be used to change self
    for (int i = call->is_method_call ? 1 : 0; i < call->arguments.count; i++) {
        AstArgument *arg = ((AstArgument **)call->arguments.items)[i];

        AstFunctionDefn *readonly = readonly_self_method(typer, arg->value);
        if (!readonly || arg->value->type == NULL || arg->value->type->kind != TYPE_POINTER) continue;
        if (arg->param_index < 0 || arg->param_index >= func_defn->parameters.count) continue;

        Type *param_type = ((AstIdentifier **)func_defn->parameters.items)[arg->param_index]->type;
        if (param_type->kind == TYPE_VARIADIC) param_type = ((TypeVariadic *)param_type)->type;
        if (param_type->kind != TYPE_POINTER) continue;

        report_readonly_self(typer, (Ast *)arg->value, readonly, "pass the pointer", arg->value);
        report_error_ast(typer->parser, LABEL_NOTE, NULL, "It could be used to change self. Pass a copy with *self instead");
        return NULL;
    }

    if (func_defn->return_types.count > 1) {
        call->head.type = (Type *) make_tuple_type_from_type_list(typer, func_defn->return_types);
    } else {
        call->head.type = ((Type **)func_defn->return_types.items)[0];
    }
    call->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;

    //
    // Allocate space for arguments and potentially for the return value in the calling function
    // @Note - We try and follow the msvc x86 calling convention ???
    // https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170#parameter-passing 
    //

    if (func_defn->is_variadic) {
        // Reserve space for the created array + slice to it
        int num_varargs = call->arguments.count - func_defn->variadic_parameter_index;
        if (call->has_positional_arguments) {
            num_varargs = call->first_positional_argument_index - func_defn->variadic_parameter_index;
        }

        if (!func_defn->is_extern) {
            // Reserve space for the created array + slice to it
            AstIdentifier *var_param = ((AstIdentifier **)func_defn->parameters.items)[func_defn->variadic_parameter_index];
            TypeVariadic *variadic = (TypeVariadic *) var_param->type;
            reserve_local_storage(typer->enclosing_function, num_varargs * variadic->type->size);
        }
    }

    for (int i = 0; i < call->lowered_arguments.count; i++) {
        AstExpr *arg = ((AstExpr **)call->lowered_arguments.items)[i];
        Type    *arg_type = arg->type;

        // Pass fixed size arrays as slices, so allocate 16 bytes for them
        if (arg_type->kind == TYPE_ARRAY && ((TypeArray *)arg_type)->array_kind == ARRAY_FIXED) {
            reserve_temporary_storage(typer->enclosing_function, 16);
        } else {
            reserve_temporary_storage(typer->enclosing_function, arg_type->size);
        }

        // Reserve for putting arguments into temporary locations
        reserve_temporary_storage(typer->enclosing_function, 8);
    }

    // Reserve space in the calling function for hidden return parameters and for storing them in temporary locations
    for (int i = 0; i < func_defn->return_types.count; i++) {
        Type *return_type = ((Type **)func_defn->return_types.items)[i];
        reserve_temporary_storage(typer->enclosing_function, return_type->size + 8);
    }

    // Reserve space for a pushed function pointer
    reserve_temporary_storage(typer->enclosing_function, 8);

    return call->head.type;
}

int get_unique_symbol_id(Typer *typer) {
    typer->next_unique_symbol_id += 1;
    return typer->next_unique_symbol_id;
}

static Type *check_function_signature_and_body(Typer *typer, AstFunctionDefn *func_defn);

// A function whose signature has an error is reported once. One with an error in its body can still be called, as its
// type is known
//
// Expression trees: a short lambda given for an Expr<F> e.g users.where(u => u.age >= minAge) is made into the calls that
// build its tree when it runs: exprBinary(">=", exprMember(exprParameter(0, "u"), "age"), exprValue(minAge)). The lambda is
// checked as a function of type F for its types, but never compiled. The tree is made from a second parse of it, where
// each part without the parameters is a value that is checked in the function around the lambda
//

// The lambdas inside the lambda of a tree whose trees are being made, e.g the p => ... of a => a.posts().where(p => ...)
static AstFunctionDefn *inner_tree_lambdas[16];
static int              inner_tree_lambda_count;

static bool is_tree_parameter(AstFunctionDefn *copy, AstExpr *expr, int *index) {
    if (expr->head.kind != AST_LITERAL || ((AstLiteral *)expr)->kind != LITERAL_IDENTIFIER) return false;
    char *name = ((AstLiteral *)expr)->as.value.identifier.name;
    for (int k = inner_tree_lambda_count - 1; k >= 0; k--) {
        AstFunctionDefn *inner = inner_tree_lambdas[k];
        for (int i = 0; i < inner->parameters.count; i++) {
            if (strcmp(((AstIdentifier **)inner->parameters.items)[i]->name, name) == 0) {
                if (index) *index = i;
                return true;
            }
        }
    }
    for (int i = 0; i < copy->parameters.count; i++) {
        if (strcmp(((AstIdentifier **)copy->parameters.items)[i]->name, name) == 0) {
            if (index) *index = i;
            return true;
        }
    }
    return false;
}

// True if the (unchecked) expression uses a parameter of the lambda. Kinds that aren't followed count as using one
static bool mentions_tree_parameter(AstFunctionDefn *copy, AstExpr *expr) {
    if (expr == NULL) return false;
    switch (expr->head.kind) {
    case AST_LITERAL:      return is_tree_parameter(copy, expr, NULL);
    case AST_ENUM_LITERAL: return false;
    case AST_BINARY:       return mentions_tree_parameter(copy, ((AstBinary *)expr)->left) || mentions_tree_parameter(copy, ((AstBinary *)expr)->right);
    case AST_UNARY:        return mentions_tree_parameter(copy, ((AstUnary *)expr)->expr);
    case AST_CAST:         return mentions_tree_parameter(copy, ((AstCast *)expr)->expr);
    case AST_MEMBER_ACCESS: return mentions_tree_parameter(copy, ((AstMemberAccess *)expr)->left); // The right side is a name
    case AST_ARRAY_ACCESS: return mentions_tree_parameter(copy, ((AstArrayAccess *)expr)->left) || mentions_tree_parameter(copy, ((AstArrayAccess *)expr)->index_expr);
    case AST_FUNCTION_CALL: {
        AstFunctionCall *call = (AstFunctionCall *)expr;
        if (mentions_tree_parameter(copy, call->expression)) return true;
        for (int i = 0; i < call->arguments.count; i++) {
            if (mentions_tree_parameter(copy, ((AstArgument **)call->arguments.items)[i]->value)) return true;
        }
        return false;
    }
    case AST_STRUCT_LITERAL: {
        AstStructLiteral *literal = (AstStructLiteral *)expr;
        for (int i = 0; i < literal->initializers.count; i++) {
            if (mentions_tree_parameter(copy, ((AstStructInitializer **)literal->initializers.items)[i]->value)) return true;
        }
        return false;
    }
    case AST_ARRAY_LITERAL: {
        AstArrayLiteral *literal = (AstArrayLiteral *)expr;
        for (int i = 0; i < literal->expressions.count; i++) {
            if (mentions_tree_parameter(copy, ((AstExpr **)literal->expressions.items)[i])) return true;
        }
        return false;
    }
    case AST_SIZEOF:
    case AST_TYPEOF:
        return false;
    default:
        return true;
    }
}

static AstExpr *tree_string(Typer *typer, char *text, Ast *at) {
    AstLiteral *literal = ast_allocate(typer->parser, sizeof(AstLiteral));
    literal->head.head       = *at;
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->kind            = LITERAL_STRING;
    literal->as.value.string.data   = text;
    literal->as.value.string.length = (int)strlen(text);
    return (AstExpr *)literal;
}

static AstExpr *tree_integer(Typer *typer, long long value, Ast *at) {
    AstLiteral *literal = ast_allocate(typer->parser, sizeof(AstLiteral));
    literal->head.head       = *at;
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->kind            = LITERAL_INTEGER;
    literal->as.value.integer = value;
    return (AstExpr *)literal;
}

static AstExpr *tree_bool(Typer *typer, bool value, Ast *at) {
    AstLiteral *literal = ast_allocate(typer->parser, sizeof(AstLiteral));
    literal->head.head       = *at;
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->kind            = LITERAL_BOOLEAN;
    literal->as.value.boolean = value;
    return (AstExpr *)literal;
}

static AstExpr *tree_null(Typer *typer, Ast *at) {
    AstLiteral *literal = ast_allocate(typer->parser, sizeof(AstLiteral));
    literal->head.head       = *at;
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->kind            = LITERAL_NULL;
    return (AstExpr *)literal;
}

// A call of one of the functions of std/prelude/ast.sd that build the tree of a lambda e.g astTreeMember(left, "age")
static AstExpr *tree_call(Typer *typer, char *name, AstExpr **args, int count, Ast *at) {
    Parser *parser = typer->parser;
    AstIdentifier *function = parser->ast_file ? lookup_from_scope(parser, parser->ast_file->scope, name) : NULL;
    if (function == NULL) {
        report_error_ast(parser, LABEL_ERROR, at, "Compiler Error: '%s' isn't in std/prelude/ast.sd", name);
        return NULL;
    }

    AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
    call->head.head       = *at;
    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    call->expression      = (AstExpr *)make_resolved_identifier_literal(typer, function, at);
    call->arguments       = da_init(count > 0 ? count : 1, sizeof(AstArgument *));
    call->type_args       = da_init(1, sizeof(Type *));
    call->paren_start_token.start = at->start;
    call->paren_start_token.end   = at->start;
    for (int i = 0; i < count; i++) {
        AstArgument *arg = generate_argument_from_expr(typer, args[i]);
        da_append(&call->arguments, arg);
    }
    return (AstExpr *)call;
}

// The name of the ast.BinaryOperator of an operator, e.g "add" of +, or NULL when a tree has no node for it
static const char *tree_operator(TokenType op) {
    switch ((int)op) {
    case TOKEN_LOGICAL_OR:      return "or";
    case TOKEN_LOGICAL_AND:     return "and";
    case TOKEN_DOUBLE_EQUAL:    return "equal";
    case TOKEN_NOT_EQUAL:       return "notEqual";
    case '<':                   return "less";
    case '>':                   return "greater";
    case TOKEN_LESS_EQUAL:      return "lessEqual";
    case TOKEN_GREATER_EQUAL:   return "greaterEqual";
    case '+':                   return "add";
    case '-':                   return "subtract";
    case '*':                   return "multiply";
    case '/':                   return "divide";
    case '%':                   return "modulo";
    case TOKEN_DOUBLE_QUESTION: return "orElse";
    default:                    return NULL;
    }
}


// The op of a node of a tree, binary or unary, as the name of the value of ast.BinaryOperator or ast.UnaryOperator
static const char *code_operator(AstExpr *node) {
    if (node->head.kind == AST_BINARY)        return tree_operator(((AstBinary *)node)->operator);
    if (node->head.kind == AST_UNARY)         return tree_unary_operator((AstUnary *)node);
    return NULL;
}

// A value of an enum of std/prelude/ast.sd, e.g .add, which takes the enum that is wanted where it is
static AstExpr *tree_enum_value(Typer *typer, const char *name, Ast *at) {
    AstEnumLiteral *literal = ast_allocate(typer->parser, sizeof(AstEnumLiteral));
    literal->head.head       = *at;
    literal->head.head.kind  = AST_ENUM_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->identifier      = ast_allocate(typer->parser, sizeof(AstIdentifier));
    literal->identifier->name = (char *)name;
    return (AstExpr *)literal;
}

static void report_not_in_tree(Typer *typer, AstExpr *expr, const char *what) {
    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "%s can't be a part of the tree of a lambda given as code (ast.Expr<F>), where it uses the parameters of the lambda", what);
    report_error_ast(typer->parser, LABEL_NOTE, NULL, "Its tree can have members of the parameters (also with ?.), comparisons, && || !, arithmetic, ??, method calls, struct literals with names, and values");
}

static AstExpr *tree_node_of(Typer *typer, AstFunctionDefn *copy, AstExpr *b, AstExpr *a);

// The calls that build the tree of an expression of the second parse 'b' of the lambda. 'a' is the same expression in the
// checked lambda, or NULL, which gives the types that a part without the parameters wants e.g the enum of .admin. A part
// with the parameters gets the type it has in the checked lambda: exprTyped<int>(exprMember(..., "age")), so that the code
// that reads the tree can ask what a part is, e.g if the receiver of a call of after() is a time.Time. A value has the
// type of its any
static AstExpr *tree_of(Typer *typer, AstFunctionDefn *copy, AstExpr *b, AstExpr *a) {
    if (a && a->head.kind != b->head.kind) a = NULL;
    AstExpr *node = tree_node_of(typer, copy, b, a);
    if (node) {   // An ast.Code has its text
        AstExpr *args[2] = { node, tree_string(typer, code_text(b), (Ast *)b) };
        node = code_call(typer, "astText", args, 2, (Ast *)b);
    }
    if (node == NULL || a == NULL || a->type == NULL || !mentions_tree_parameter(copy, b)) return node;

    Type *type = a->type;
    if (type->kind == TYPE_TUPLE || type->kind == TYPE_VOID || type->kind == TYPE_FUNCTION || is_untyped_type(type)) return node;
    AstExpr *typed = tree_call(typer, "astTreeTyped", &node, 1, (Ast *)b);
    if (typed == NULL) return NULL;
    da_append(&((AstFunctionCall *)typed)->type_args, type);
    return typed;
}

AstFunctionDefn *new_function_defn(Parser *parser);

// The short lambda () => expr, made in the current scope, e.g for the value of a part of the code of a lambda
static AstFunctionDefn *make_thunk(Typer *typer, AstExpr *expr, Ast *at) {
    Parser *parser = typer->parser;
    AstBlock        *saved_scope    = parser->current_scope;
    AstFunctionDefn *saved_function = parser->enclosing_function;
    parser->current_scope      = typer->current_scope;
    parser->enclosing_function = typer->enclosing_function;

    AstFunctionDefn *thunk = new_function_defn(parser);
    thunk->is_lambda         = true;
    thunk->is_short_lambda   = true;
    thunk->infer_return_type = true;
    thunk->type_params = da_init(1, sizeof(AstIdentifier *));
    thunk->instances   = da_init(1, sizeof(AstFunctionDefn *));
    thunk->default_parameter_index = -1;
    thunk->calling_convention = CALLING_CONV_SAAD;
    parser->enclosing_function = thunk;
    thunk->body = new_block(parser, BLOCK_IMPERATIVE);
    thunk->body->head.start = expr->head.start;
    thunk->body->head.end   = expr->head.end;

    AstReturn *ret = ast_allocate(parser, sizeof(AstReturn));
    ret->head.kind  = AST_RETURN;
    ret->head.file  = expr->head.file;
    ret->head.start = expr->head.start;
    ret->head.end   = expr->head.end;
    ret->values     = da_init(1, sizeof(AstExpr *));
    da_append(&ret->values, expr);
    ret->enclosing_function = thunk;
    da_append(&thunk->body->statements, ret);
    close_block(parser);
    parser->current_scope      = saved_scope;
    parser->enclosing_function = saved_function;

    Type *void_type = primitive_type(PRIMITIVE_VOID);
    da_append(&thunk->return_types, void_type);
    AstIdentifier *ident = make_identifier_from_string(parser, "lambda", NULL);
    ident->flags |= IDENTIFIER_IS_NAME_OF_FUNCTION;
    thunk->identifier       = ident;
    thunk->head.head.kind  = AST_FUNCTION_DEFN;
    thunk->head.head.file  = expr->head.file;
    thunk->head.head.start = at->start;
    thunk->head.head.end   = at->end;

    TypeFunction *type = type_alloc(&parser->type_table, sizeof(TypeFunction));
    type->head.head.kind  = AST_TYPE;
    type->head.head.file  = expr->head.file;
    type->head.head.start = at->start;
    type->head.head.end   = at->end;
    type->head.kind       = TYPE_FUNCTION;
    type->head.size       = 8;
    type->node            = thunk;
    ident->type = (Type *)type;
    return thunk;
}

static AstExpr *tree_node_of(Typer *typer, AstFunctionDefn *copy, AstExpr *b, AstExpr *a) {
    Ast *at = (Ast *)b;

    if (!mentions_tree_parameter(copy, b)) {
        if (b->head.kind == AST_LITERAL && ((AstLiteral *)b)->kind == LITERAL_NULL) return tree_call(typer, "astTreeNull", NULL, 0, at);
        if (a && (a->head.flags & AST_FLAG_TREE_VALUE_OF_RESULTS)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)b, "This call gives a value and an error, so it can't be a value of the tree. Call it before the lambda, and use its value");
            return NULL;
        }

        // An enum value e.g .admin gets the type it has in the lambda, as the any of exprValue doesn't say it
        if (b->head.kind == AST_ENUM_LITERAL && !((AstEnumLiteral *)b)->explicit_type && a && a->type && a->type->kind == TYPE_ENUM) {
            ((AstEnumLiteral *)b)->explicit_type = a->type;
        }
        // The code of a lambda (ast.sd): the part is computed when value() of its node is called, by a lambda that
        // captures what it uses, e.g () => time.now().addDays(-7)
        AstExpr *thunk = (AstExpr *)make_thunk(typer, b, at);
        return code_call(typer, "astTreeLazy", &thunk, 1, at);
    }

    switch (b->head.kind) {
    case AST_LITERAL: {
        int index = 0;
        is_tree_parameter(copy, b, &index);
        AstExpr *args[2] = { tree_integer(typer, index, at), tree_string(typer, ((AstLiteral *)b)->as.value.identifier.name, at) };
        return tree_call(typer, "astTreeParameter", args, 2, at);
    }
    case AST_MEMBER_ACCESS: {
        AstMemberAccess *ma = (AstMemberAccess *)b;
        // a?.b is a.b, as a part of SQL is NULL when a is
        if (ma->right->head.kind != AST_LITERAL || ((AstLiteral *)ma->right)->kind != LITERAL_IDENTIFIER) { report_not_in_tree(typer, b, "This member access"); return NULL; }
        AstExpr *left = tree_of(typer, copy, ma->left, a ? ((AstMemberAccess *)a)->left : NULL);
        if (!left) return NULL;
        AstExpr *args[2] = { left, tree_string(typer, ((AstLiteral *)ma->right)->as.value.identifier.name, at) };
        return tree_call(typer, "astTreeMember", args, 2, at);
    }
    case AST_UNARY: {
        AstUnary *unary = (AstUnary *)b;
        const char *op = unary->operator == OP_NOT ? "not" : unary->operator == OP_UNARY_MINUS ? "negate" : NULL;
        if (!op) { report_not_in_tree(typer, b, "This operator"); return NULL; }
        AstExpr *operand = tree_of(typer, copy, unary->expr, a ? ((AstUnary *)a)->expr : NULL);
        if (!operand) return NULL;
        AstExpr *args[2] = { tree_enum_value(typer, op, at), operand };
        return tree_call(typer, "astTreeUnary", args, 2, at);
    }
    case AST_BINARY: {
        AstBinary *binary = (AstBinary *)b;
        const char *op = tree_operator(binary->operator);
        if (!op) { report_not_in_tree(typer, b, "This operator"); return NULL; }
        AstExpr *left  = tree_of(typer, copy, binary->left,  a ? ((AstBinary *)a)->left  : NULL);
        if (!left) return NULL;
        AstExpr *right = tree_of(typer, copy, binary->right, a ? ((AstBinary *)a)->right : NULL);
        if (!right) return NULL;
        AstExpr *args[3] = { tree_enum_value(typer, op, at), left, right };
        return tree_call(typer, "astTreeBinary", args, 3, at);
    }
    case AST_FUNCTION_CALL: {
        AstFunctionCall *call   = (AstFunctionCall *)b;
        AstFunctionCall *a_call = (AstFunctionCall *)a;
        AstExpr *object = NULL;
        char    *name   = NULL;
        if (call->expression->head.kind == AST_MEMBER_ACCESS) {
            AstMemberAccess *ma = (AstMemberAccess *)call->expression;
            if (ma->right->head.kind != AST_LITERAL) { report_not_in_tree(typer, b, "This call"); return NULL; } // a?.m() is a.m()
            name   = ((AstLiteral *)ma->right)->as.value.identifier.name;
            AstExpr *a_object = a_call && a_call->expression->head.kind == AST_MEMBER_ACCESS ? ((AstMemberAccess *)a_call->expression)->left : NULL;
            object = tree_of(typer, copy, ma->left, a_object);
            if (!object) return NULL;
        } else if (call->expression->head.kind == AST_LITERAL && ((AstLiteral *)call->expression)->kind == LITERAL_IDENTIFIER && !is_tree_parameter(copy, call->expression, NULL)) {
            name   = ((AstLiteral *)call->expression)->as.value.identifier.name;
            object = tree_null(typer, at);
        } else {
            report_not_in_tree(typer, b, "This call");
            return NULL;
        }

        AstExpr *args[2] = { object, tree_string(typer, name, at) };
        AstExpr *node = tree_call(typer, "astTreeCall", args, 2, at);
        for (int i = 0; node && i < call->arguments.count; i++) {
            AstArgument *arg = ((AstArgument **)call->arguments.items)[i];
            if (arg->ident) { report_not_in_tree(typer, (AstExpr *)arg->value, "A named argument"); return NULL; }
            // A method call that was checked has its receiver as its first argument
            int shift = a_call ? a_call->arguments.count - call->arguments.count : -1;
            AstExpr *a_value = a_call && (shift == 0 || shift == 1) ? ((AstArgument **)a_call->arguments.items)[i + shift]->value : NULL;
            AstExpr *value = tree_of(typer, copy, arg->value, a_value);
            if (!value) return NULL;
            AstExpr *add[3] = { node, tree_string(typer, "", at), value };
            node = tree_call(typer, "astTreeArgument", add, 3, at);
        }
        return node;
    }
    case AST_STRUCT_LITERAL: {
        AstStructLiteral *literal = (AstStructLiteral *)b;
        // A struct literal with a type, e.g Stats{name: a.name, posts: a.posts().count()}, is an object with the names of
        // its fields. A value without a name is for the field after the one before it, like when it is checked
        AstStruct *typed = NULL;
        if (literal->explicit_type) {
            AstStructLiteral *checked = a && a->head.kind == AST_STRUCT_LITERAL ? (AstStructLiteral *)a : NULL;
            Type *type = checked ? checked->explicit_type : NULL;
            if (!type || type->kind != TYPE_STRUCT || ((TypeStruct *)type)->node->is_union) { report_not_in_tree(typer, b, "A literal of this type"); return NULL; }
            typed = ((TypeStruct *)type)->node;
        }
        int next_field = 0;
        AstExpr *node = tree_call(typer, "astTreeObject", NULL, 0, at);
        for (int i = 0; node && i < literal->initializers.count; i++) {
            AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[i];
            char *member_name = NULL;
            if (typed) {
                // The fields of the struct, without its methods
                int field = 0;
                for (int k = 0; k < typed->members->identifiers.count; k++) {
                    AstIdentifier *member = ((AstIdentifier **)typed->members->identifiers.items)[k];
                    if ((member->flags & IDENTIFIER_IS_STRUCT_METHOD) || (member->type && member->type->kind == TYPE_FUNCTION)) continue;
                    if (init->designator ? strcmp(member->name, init->designator->name) == 0 : field == next_field) {
                        member_name = member->name;
                        next_field  = field + 1;
                        break;
                    }
                    field++;
                }
                if (!member_name) { report_not_in_tree(typer, init->value, "A value for a field that isn't there"); return NULL; }
            } else {
                AstLiteral *implied = init->designator ? NULL : implied_member_name(init->value);
                if (init->designator == NULL && implied == NULL) { report_not_in_tree(typer, init->value, "A member without a name"); return NULL; }
                member_name = init->designator ? init->designator->name : implied->as.value.identifier.name;
            }
            // The same member of the checked literal, whose members are sorted, gives the types, e.g of an enum value
            AstExpr *a_value = NULL;
            if (a && a->head.kind == AST_STRUCT_LITERAL) {
                AstStructLiteral *checked = (AstStructLiteral *)a;
                for (int j = 0; j < checked->initializers.count; j++) {
                    AstStructInitializer *c = ((AstStructInitializer **)checked->initializers.items)[j];
                    char *checked_name = c->member ? c->member->name : c->designator ? c->designator->name : NULL;
                    if (checked_name && strcmp(checked_name, member_name) == 0) a_value = c->value;
                }
            }
            AstExpr *value = tree_of(typer, copy, init->value, a_value);
            if (!value) return NULL;
            AstExpr *add[3] = { node, tree_string(typer, member_name, at), value };
            node = tree_call(typer, "astTreeArgument", add, 3, at);
        }
        return node;
    }
    case AST_FUNCTION_DEFN: {
        // A lambda in the lambda, e.g the p => p.status == .published of a => a.posts().where(p => ...).count(). Its
        // parameter is a parameter of the tree in its body
        AstFunctionDefn *inner   = (AstFunctionDefn *)b;
        AstFunctionDefn *checked = a && a->head.kind == AST_FUNCTION_DEFN ? (AstFunctionDefn *)a : NULL;
        if (!inner->is_short_lambda || inner->parameters.count != 1 || inner_tree_lambda_count == 16) { report_not_in_tree(typer, b, "A lambda that isn't of one parameter and one expression"); return NULL; }
        Ast *statement = inner->body->statements.count == 1 ? ((Ast **)inner->body->statements.items)[0] : NULL;
        if (!statement || statement->kind != AST_RETURN) { report_not_in_tree(typer, b, "This lambda"); return NULL; }
        AstExpr *body = ((AstExpr **)((AstReturn *)statement)->values.items)[0];
        AstExpr *checked_body = NULL;
        if (checked && checked->body && checked->body->statements.count == 1) {
            Ast *s = ((Ast **)checked->body->statements.items)[0];
            if (s->kind == AST_RETURN) checked_body = ((AstExpr **)((AstReturn *)s)->values.items)[0];
        }
        inner_tree_lambdas[inner_tree_lambda_count++] = inner;
        AstExpr *tree = tree_of(typer, copy, body, checked_body);
        inner_tree_lambda_count--;
        if (!tree) return NULL;
        AstExpr *args[2] = { tree_string(typer, ((AstIdentifier **)inner->parameters.items)[0]->name, at), tree };
        return tree_call(typer, "astTreeLambda", args, 2, at);
    }
    case AST_CAST:          report_not_in_tree(typer, b, "A cast"); return NULL;
    case AST_ARRAY_ACCESS:  report_not_in_tree(typer, b, "Indexing"); return NULL;
    default:                report_not_in_tree(typer, b, "This expression"); return NULL;
    }
}

// Checks a short lambda e.g x => x * 2, with the types of its parameters, and its return type, or NULL to take the type of its expression
Type *check_short_lambda(Typer *typer, AstFunctionDefn *lambda, Type **param_types, int count, Type *return_type) {
    if (lambda->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) return lambda->head.type;
    if (lambda->head.head.flags & AST_FLAG_HAS_ERRORS) return NULL;

    if (count != lambda->parameters.count) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)lambda, "The lambda has %d parameter%s, but a function of %d is wanted here", lambda->parameters.count, lambda->parameters.count == 1 ? "" : "s", count);
        lambda->head.head.flags |= AST_FLAG_HAS_ERRORS;
        return NULL;
    }

    for (int i = 0; i < count; i++) {
        AstIdentifier *param = ((AstIdentifier **)lambda->parameters.items)[i];
        if (param_types[i]->kind == TYPE_ARRAY && ((TypeArray *)param_types[i])->array_kind == ARRAY_FIXED) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)param, "The parameter '%s' of the lambda would be the fixed size array %s, which can't be a parameter", param->name, text_bold(type_to_str(param_types[i])));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Use a slice or a list for the elements e.g [..][..]int");
            lambda->head.head.flags |= AST_FLAG_HAS_ERRORS;
            return NULL;
        }
        param->type       = param_types[i];
        param->decl->type = param_types[i];
    }

    if (return_type) {
        ((Type **)lambda->return_types.items)[0] = return_type;
        lambda->infer_return_type = false;
    }
    return check_function_defn(typer, lambda);
}

// Checks a short lambda as a function of the given type
static Type *check_short_lambda_as(Typer *typer, AstFunctionDefn *lambda, Type *ctx_type) {
    AstFunctionDefn *signature = ((TypeFunction *)ctx_type)->node;
    if (signature->return_types.count > 1) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)lambda, "A lambda of one expression gives one value, but here a function of type %s is wanted", text_bold(type_to_str(ctx_type)));
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Write it as a function with a body e.g (x: int) -> (int, int) { return x, x; }");
        return NULL;
    }

    Type *param_types[32];
    int count = signature->parameters.count < 32 ? signature->parameters.count : 32;
    for (int i = 0; i < count; i++) {
        Type *type = ((AstIdentifier **)signature->parameters.items)[i]->type;
        param_types[i] = type ? resolve_type(typer, type) : NULL;
        if (param_types[i] == NULL) return NULL;
    }
    Type *return_type = signature->return_types.count == 1 ? resolve_type(typer, ((Type **)signature->return_types.items)[0]) : NULL;
    return check_short_lambda(typer, lambda, param_types, count, return_type);
}


// A lambda used where a function of some type is wanted. A short lambda takes the types of its parameters from it
Type *check_lambda_expression(Typer *typer, AstFunctionDefn *lambda, Type *ctx_type) {
    if (ctx_type && ctx_type->kind == TYPE_GENERIC_INSTANCE) ctx_type = resolve_type(typer, ctx_type);

    if (!lambda->is_short_lambda || (lambda->head.head.flags & AST_FLAG_IS_TYPE_CHECKED)) return check_function_defn(typer, lambda);
    if (ctx_type && ctx_type->kind == TYPE_FUNCTION) return check_short_lambda_as(typer, lambda, ctx_type);

    if (lambda->parameters.count == 0) return check_short_lambda(typer, lambda, NULL, 0, NULL); // () => expr needs nothing from where it is used

    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)lambda, "Can't infer the types of the parameters of the lambda, as no function type is wanted here");
    report_error_ast(typer->parser, LABEL_HINT, NULL, "Give the variable a type e.g f: (int) -> int = x => x * 2, or write the types e.g (x: int) -> int { return x * 2; }");
    lambda->head.head.flags |= AST_FLAG_HAS_ERRORS;
    return NULL;
}

Type *check_function_defn(Typer *typer, AstFunctionDefn *func_defn) {
    if (func_defn->head.head.flags & AST_FLAG_HAS_ERRORS) return NULL;
    int calls_start = attributed_calls.count;   // Of the calls of functions with attributes in it

    // A function is checked in its own file, also when a call checks it before its file got to it, e.g a method of a
    // namespace that the caller's namespace imports, and which imports it back. In the file of the caller, its uses of
    // its own private names looked like uses from outside their namespace
    AstFile *file_before        = typer->current_file;
    AstFile *parser_file_before = typer->parser->current_file;
    if (func_defn->head.head.file) {
        typer->current_file         = func_defn->head.head.file;
        typer->parser->current_file = func_defn->head.head.file;
    }
    Type *type = check_function_signature_and_body(typer, func_defn);
    typer->current_file         = file_before;
    typer->parser->current_file = parser_file_before;

    if (type == NULL && !(func_defn->head.head.flags & AST_FLAG_IS_TYPE_CHECKED)) func_defn->head.head.flags |= AST_FLAG_HAS_ERRORS;
    if (type && func_defn->symbol_name) function_checked(typer, func_defn, calls_start);
    attributed_calls.count = calls_start;
    return type;
}

static Type *check_function_signature_and_body(Typer *typer, AstFunctionDefn *func_defn) {
    if (func_defn->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) {
        return func_defn->head.type;
    }

    if (is_generic_function(func_defn)) {
        return check_generic_function_defn(typer, func_defn);
    }

    // Check the parameters
    push_enclosing_function(typer, func_defn);

    // Change the scope to the function body, as that is where the parameters currently live.
    AstBlock *scope_before_function_entry = typer->current_scope;
    typer->current_scope = func_defn->body;

    for (int i = 0; i < func_defn->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[i];
        int locals_before = typer->function_locals.count;
        bool ok = check_declaration(typer, param->decl);
        if (typer->function_locals.count > locals_before) typer->function_locals.count = locals_before;   // A parameter isn't warned about
        if (!ok) return NULL;

        if (param->type->kind == TYPE_ARRAY && ((TypeArray *)param->type)->array_kind == ARRAY_FIXED) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)param, "Use of fixed size array as parameter. Passing a fixed size array is always done by slice (data + count)");

            TypeArray *array_type = (TypeArray *) param->type;
            array_type->array_kind = ARRAY_SLICE;
            report_error_ast(typer->parser, LABEL_HINT, (Ast *)array_type, "Make the parameter a slice type: %s", type_to_str((Type *)array_type));
            return NULL;
        }

        if (param->type->kind == TYPE_VARIADIC) {
            func_defn->is_variadic = true;
            func_defn->variadic_parameter_index = i;

            if (i != func_defn->parameters.count - 1 && !func_defn->has_default_parameters) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *) param, "Variadic parameters must appear as the last normal parameter");
                return NULL;
            }
        }
    }

    // Check the return type/s
    for (int i = 0; i < func_defn->return_types.count; i++) {
        Type **return_type_ptr = &((Type **)func_defn->return_types.items)[i];
        Type *resolved_type = resolve_type(typer, *return_type_ptr);
        if (!resolved_type) return NULL;
        *return_type_ptr = resolved_type;

        if (func_defn->return_types.count > 1 && resolved_type->kind == TYPE_VOID) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)resolved_type, "Function with multiple return values are not allowed to return type void");
            return NULL;
        }

        if (resolved_type->kind == TYPE_ARRAY && ((TypeArray *)resolved_type)->array_kind == ARRAY_FIXED) {
            TypeArray *array_type = (TypeArray *) resolved_type;
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)resolved_type, "A function can't return a fixed size array, e.g %s", type_to_str(resolved_type));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Return a list, e.g [..]%s, or a struct with the array as a member. A slice of an array of the function would point to memory that is gone when it returns",
                type_to_str(array_type->elem_type));
            return NULL;
        }
    }

    if (func_defn->is_extern) {
        // Limit what C calls can have as a function signature
        if (func_defn->return_types.count > 1) {
            Type *last_return_type = ((Type **)func_defn->return_types.items)[func_defn->return_types.count - 1];
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)last_return_type, "Only 1 return type is allowed for external C functions");
            return NULL;
        }
        if (func_defn->is_method) {
            AstIdentifier *receiver = ((AstIdentifier **)func_defn->parameters.items)[0];
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)receiver, "Methods are not allowed for external C functions");
            return NULL;
        }
    }

    TypeFunction *func_type = ast_allocate(typer->parser, sizeof(TypeFunction));
    func_type->head.head.kind  = AST_TYPE;
    func_type->head.head.start = func_defn->head.head.start;
    func_type->head.head.end   = func_defn->head.head.end;
    func_type->head.kind       = TYPE_FUNCTION;
    func_type->head.size       = 8;
    func_type->node            = func_defn;


    // Do method specific stuff
    if (func_defn->is_method) {
        func_defn->receiver = ((AstIdentifier**)func_defn->parameters.items)[0];
        Type *receiver_type = func_defn->receiver->type;

        // The receiver is a struct, a string, a primitive or an enum, or a pointer to one of those
        Type *receiver_value_type = receiver_type->kind == TYPE_POINTER ? ((TypePointer *)receiver_type)->pointer_to : receiver_type;
        TypeStruct *receiver_struct = method_holder_of(typer, receiver_value_type);
        if (receiver_struct == NULL) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)receiver_type, "Receiver type must be a struct, a string, a primitive type, an enum or any, or a pointer to one of those. Got type %s", text_bold(type_to_str(receiver_type)));
            report_error_ast(typer->parser, LABEL_NOTE, NULL, "Methods on arrays and pointers to pointers are not supported yet");
            return NULL;
        }

        // Add the function as a member of the receiver struct
        if (!func_defn->is_registered_method) {
            bool ok = register_method(typer, func_defn, receiver_struct);
            if (!ok) return NULL;
        }

        func_defn->receiver_struct = receiver_struct;
    }


    if (!check_no_private_types_in_signature(typer, func_defn)) return NULL;
    if (func_defn->operator_token && !check_operator_signature(typer, func_defn)) return NULL;

    // Mark the function as fully typed, when we have typechecked the function signature
    // @Note: We mark it typechecked here so that if the function recurses on itself, then the recursive call knows that it shouldn't typecheck the function definition again
    func_defn->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    func_defn->head.type = (Type *) func_type;

    // Check the body
    int locals_start = typer->function_locals.count;
    bool ok = check_block(typer, func_defn->body);
    if (ok) warn_unused_locals(typer, func_defn, locals_start);
    if (typer->function_locals.count > locals_start) typer->function_locals.count = locals_start;
    if (!ok) return NULL;

    // Close function scope
    pop_enclosing_function(typer);
    typer->current_scope = scope_before_function_entry;

    // Do a narrow scan for a return statement
    ok = check_if_function_needs_a_return(typer, func_defn);
    if (!ok) return NULL;


    // Assign a symbol name to the function
    if (func_defn->is_lambda) {

        if (func_defn->is_method) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func_defn, "A method can't be declared inside a function");
            return NULL;
        } else {

            // @Cleanup @Speed: Use a string buffer located in Parser to allocate the strings instead of malloc
            func_defn->symbol_name = malloc(64);

            int id = get_unique_symbol_id(typer);
            sprintf(func_defn->symbol_name, "lambda_%d", id);
        }

    } else {
        if (func_defn->is_method) {
            // Instances of generic structs have names like 'Pair<int, *float>' that are not valid asm symbols, so they are mangled e.g Pair$int$Pfloat.foo
            StringBuilder sb = sb_init(32);
            append_mangled_name(&sb, func_defn->receiver_struct->identifier->name);
            sb_append(&sb, ".%s", func_defn->identifier->name);
            func_defn->symbol_name = sb_to_string(&sb);
        } else if (func_defn->generic_function && func_defn->generic_function->method_struct) {
            // e.g Random.choice$int, so it doesn't clash with a function choice<T>
            StringBuilder sb = sb_init(32);
            append_mangled_name(&sb, func_defn->generic_function->method_struct->identifier->name);
            sb_append(&sb, ".%s", func_defn->identifier->name);
            func_defn->symbol_name = sb_to_string(&sb);
        } else if (func_defn->operator_token) {
            func_defn->symbol_name = operator_symbol_name(func_defn);
        } else if (func_defn->static_of && func_defn->static_target && func_defn->static_target->kind != TYPE_NAME && func_defn->static_target->kind != TYPE_GENERIC_INSTANCE && !func_defn->static_struct) {
            // A @static function of an extend block of a type that isn't a struct e.g int.zero
            StringBuilder sb = sb_init(32);
            append_mangled_name(&sb, type_to_str(func_defn->static_target));
            sb_append(&sb, ".%s", func_defn->identifier->name);
            func_defn->symbol_name = sb_to_string(&sb);
        } else if (func_defn->static_struct) {
            // A function declared inside a struct e.g Vec.make, or List$int.make in an instance of a generic struct
            StringBuilder sb = sb_init(32);
            append_mangled_name(&sb, func_defn->static_struct->identifier->name);
            sb_append(&sb, ".%s", func_defn->identifier->name);
            func_defn->symbol_name = sb_to_string(&sb);
        } else {
            func_defn->symbol_name = func_defn->identifier->name;
        }

        // Functions of a namespace get it as a prefix e.g game$physics$collide, so that namespaces can have functions with the same name
        AstFile *file = func_defn->head.head.file;
        if (file && file->ns && !func_defn->is_extern) {
            StringBuilder sb = sb_init(32);
            for (char *c = file->ns->name; *c; c++) sb_append(&sb, "%c", *c == '.' ? '$' : *c);
            sb_append(&sb, "$%s", func_defn->symbol_name);
            func_defn->symbol_name = sb_to_string(&sb);
        }
    }

    if (func_defn->generic_function && !func_defn->is_method) {
        // Instances get a symbol named after their type arguments e.g max$i64 or set$i32$string. Methods are already named after their receiver
        StringBuilder sb = sb_init(32);
        sb_append(&sb, "%s", func_defn->symbol_name);
        for (int i = 0; i < func_defn->type_args.count; i++) {
            sb_append(&sb, "$");
            append_mangled_name(&sb, type_to_str(((Type **)func_defn->type_args.items)[i]));
        }
        func_defn->symbol_name = sb_to_string(&sb);
    }

    // The name for a debugger, written like in the program, e.g json.Parser.parse, List<int>.add or max<int>
    {
        StringBuilder sb = sb_init(32);
        AstFile *file = func_defn->head.head.file;
        if (file && file->ns && !func_defn->is_extern && !func_defn->is_lambda) sb_append(&sb, "%s.", file->ns->name);
        if (func_defn->is_lambda) {
            sb_append(&sb, "%s", func_defn->symbol_name);
        } else {
            if (func_defn->is_method) sb_append(&sb, "%s.", func_defn->receiver_struct->identifier->name);
            else if (func_defn->generic_function && func_defn->generic_function->method_struct) sb_append(&sb, "%s.", func_defn->generic_function->method_struct->identifier->name);
            else if (func_defn->static_struct) sb_append(&sb, "%s.", func_defn->static_struct->identifier->name);
            sb_append(&sb, "%s", func_defn->identifier->name);
        }
        if (func_defn->generic_function && !func_defn->is_method && func_defn->type_args.count > 0) {
            sb_append(&sb, "<");
            for (int i = 0; i < func_defn->type_args.count; i++) {
                sb_append(&sb, "%s%s", i > 0 ? ", " : "", type_to_str(((Type **)func_defn->type_args.items)[i]));
            }
            sb_append(&sb, ">");
        }
        func_defn->display_name = sb_to_string(&sb);
    }

    // Build up the lowered representation of the parameter list for the function (to simplify codegen)
    func_defn->lowered_return_params = da_init(func_defn->return_types.count, sizeof(AstIdentifier *));
    func_defn->lowered_params = da_init(func_defn->return_types.count + func_defn->parameters.count, sizeof(AstIdentifier *));

    switch (func_defn->calling_convention) {
    case CALLING_CONV_SAAD:
        // Return types gets to be hidden out parameters in the lowered representation
        for (int i = 0; i < func_defn->return_types.count; i++) {
            Type *return_type = ((Type **)func_defn->return_types.items)[i];
    
            if (return_type->kind == TYPE_VOID) {
                // Skip
                continue;
            }
    
            Type *ptr_return_type = (Type *) generate_pointer_to_type(typer->parser, return_type);
            char *param_name = malloc(16);
            sprintf(param_name, "ret_%d", i);
            AstIdentifier *param = generate_identifier(typer->parser, param_name, ptr_return_type, 0);
            da_append(&func_defn->lowered_params, param);
            da_append(&func_defn->lowered_return_params, param);
        }
    
        for (int i = 0; i < func_defn->parameters.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[i];

            if (param->type->kind == TYPE_VARIADIC) {
                // Lower a variadic parameter to a slice
                TypeVariadic *variadic = (TypeVariadic *)param->type;
                TypeArray *slice_type = generate_slice_of(typer->parser, variadic->type);

                AstIdentifier *lowered_var_param = generate_identifier(typer->parser, param->name, (Type *) slice_type, 0);
                lowered_var_param->scope = param->scope;
                param->ident_override = lowered_var_param;

                da_append(&func_defn->lowered_params, lowered_var_param);
                continue;
            }

            da_append(&func_defn->lowered_params, param);
        }
    break;
    case CALLING_CONV_MSVC:
        // Link to the ABI
        // https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170
        assert(func_defn->return_types.count <= 1);
        assert(!func_defn->is_method);

        // A large return value (> 8 bytes) needs to be allocated by the caller and the pointer to it is passed as a hidden return parameter
        Type *return_type = ((Type **)func_defn->return_types.items)[0];
        if (return_type->size > 8) {
            Type *ptr_return_type = (Type *) generate_pointer_to_type(typer->parser, return_type);
            AstIdentifier *param = generate_identifier(typer->parser, "ret0", ptr_return_type, 0);
            da_append(&func_defn->lowered_params, param);
            da_append(&func_defn->lowered_return_params, param);
        }

        for (int i = 0; i < func_defn->parameters.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[i];
            da_append(&func_defn->lowered_params, param);
        }
    break;
    }

    //
    // Do sizing for parameters
    //
    for (int i = 0; i < func_defn->lowered_params.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func_defn->lowered_params.items)[i];
        reserve_local_storage(func_defn, param->type->size);
    }

    return (Type *) func_type;
}

Type *check_enum_defn(Typer *typer, AstEnum *ast_enum) {
    TypeEnum *enum_defn = (TypeEnum *) ast_enum->identifier->type;
    assert(enum_defn != NULL);

    if (ast_enum->head.flags & AST_FLAG_IS_TYPE_CHECKED) {
        return (Type *) enum_defn;
    }

    if (ast_enum->failed) return NULL;

    ast_enum->is_being_checked = true;
    Type *result = check_enum_values(typer, ast_enum);
    ast_enum->is_being_checked = false;
    if (!result) ast_enum->failed = true;
    return result;
}

Type *check_enum_values(Typer *typer, AstEnum *ast_enum) {
    TypeEnum *enum_defn = (TypeEnum *) ast_enum->identifier->type;
    int min_value = 0;
    int max_value = 0;
    int auto_increment_value = 0;

    for (int i = 0; i < ast_enum->enumerators.count; i++) {
        AstEnumerator *etor = ((AstEnumerator **)(ast_enum->enumerators.items))[i];
        if (etor->expr) {
            Type *ok = check_expression(typer, etor->expr, (Type *)(enum_defn)); // Type definition of the enum gets to be the ctx type so we can refer to enum members inside the enum with the shorthand syntax .ENUM_MEMBER
            if (!ok) return NULL;

            AstExpr *const_expr = simplify_expression(typer->const_evaluator, typer->current_scope, etor->expr); // @ScopeRefactoring - We still need to give enums their own scope. This probably doesn't work!!!
            if (const_expr->head.kind != AST_LITERAL) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(etor->expr), "Value must be a constant expression");
                return NULL;
            }
            if (const_expr->type->kind != TYPE_INTEGER) { // @Robustness - Check that the value of the integer does not overflow the backing type if made explicit. Maybe if the value goes beyond the default int we promote the integer type to fit the largest value???
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(etor->expr), "Enum value must have type int, but value is of type %s", type_to_str(etor->expr->type));
                return NULL;
            }

            etor->value = ((AstLiteral *)(const_expr))->as.value.integer;
            auto_increment_value = etor->value + 1;
        } else if (ast_enum->is_flags) {
            // The next bit that no value before has, e.g 1, 2, 4, and 8 after all = 7
            int64_t bit = 1;
            while (bit <= max_value) bit <<= 1;
            etor->value = bit;
        } else {
            etor->value = auto_increment_value;
            auto_increment_value++;
        }

        if (etor->value < min_value) min_value = etor->value;
        if (etor->value > max_value) max_value = etor->value;
        
        AstEnumerator *enumerator_with_same_value = enum_value_is_unique(ast_enum, etor->value);
        if (enumerator_with_same_value) {
            Ast *site = (Ast *) etor->expr;
            if (!site) site = (Ast *) etor;
            report_error_ast(typer->parser, LABEL_ERROR, site, "Enum values must be unique. Both '%s' and '%s' have value %d", etor->name, enumerator_with_same_value->name, etor->value);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(enumerator_with_same_value), "Here is the enum member with the same value ...");
            return NULL;
        }

        // A value may be named like what every enum has, e.g count: the enum's own value comes first, see extend enum E
        etor->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    }

    enum_defn->head.size = enum_defn->backing_type->size;
    enum_defn->min_value = min_value;
    enum_defn->max_value = max_value;

    if (!check_enum_groups(typer, ast_enum)) return NULL;
    if (ast_enum->has_subtypes && !ast_enum->base) {
        char *name = ast_enum->identifier ? ast_enum->identifier->name : "Kind";
        report_error_ast(typer->parser, LABEL_ERROR, ast_enum->identifier ? (Ast *)ast_enum->identifier : (Ast *)ast_enum, "An enum with subtypes is the kind of a struct, which it names");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "e.g %s :: enum: Node { ... }, with a member 'kind: %s' in Node", name, name);
        return NULL;
    }

    ast_enum->head.flags |= AST_FLAG_IS_TYPE_CHECKED;

    return (Type *)enum_defn;
}

static AstEnumerator *find_enum_group(AstEnum *enum_defn, char *name) {
    for (int i = 0; i < enum_defn->groups.count; i++) {
        AstEnumerator *group = ((AstEnumerator **)enum_defn->groups.items)[i];
        if (strcmp(group->name, name) == 0) return group;
    }
    return NULL;
}

// The names of the values and of the groups of an enum, 'expr: Expr { ... }', are each used once
static bool check_enum_groups(Typer *typer, AstEnum *ast_enum) {
    for (int i = 1; i < ast_enum->enumerators.count; i++) {
        AstEnumerator *etor = ((AstEnumerator **)ast_enum->enumerators.items)[i];
        for (int j = 0; j < i; j++) {
            AstEnumerator *before = ((AstEnumerator **)ast_enum->enumerators.items)[j];
            if (strcmp(before->name, etor->name) != 0) continue;
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)etor, "'%s' is the name of two values of '%s'", etor->name, ast_enum->identifier->name);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)before, "Here is the other one");
            return false;
        }
    }
    if (ast_enum->groups.count == 0) return true;
    if (ast_enum->is_flags) {
        report_error_ast(typer->parser, LABEL_ERROR, ((Ast **)ast_enum->groups.items)[0], "An enum flags can't have groups of values");
        return false;
    }
    for (int i = 0; i < ast_enum->groups.count; i++) {
        AstEnumerator *group = ((AstEnumerator **)ast_enum->groups.items)[i];
        AstEnumerator *other = find_enum_member(ast_enum, group->name);
        if (!other) {
            for (int j = 0; j < i; j++) {
                AstEnumerator *before = ((AstEnumerator **)ast_enum->groups.items)[j];
                if (strcmp(before->name, group->name) == 0) { other = before; break; }
            }
        }
        if (other) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)group, "'%s' is the name of a group and of %s of '%s'", group->name, other->is_group ? "another group" : "a value", ast_enum->identifier->name);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)other, "Here is the other one");
            return false;
        }
        group->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    }
    return true;
}

AstEnumerator *find_enum_member(AstEnum *enum_defn, char *name) {
    for (int i = 0; i < enum_defn->enumerators.count; i++) {
        AstEnumerator *etor = ((AstEnumerator **)(enum_defn->enumerators.items))[i];
        if (strcmp(etor->name, name) == 0) {
            return etor;
        }
    }

    return NULL;
}

Type *check_enum_literal(Typer *typer, AstEnumLiteral *literal, Type *lhs_type) {
    // A variant without a value of the union that is wanted e.g 'return .none;' for an Option<int>
    if (!literal->explicit_type && lhs_type && lhs_type->kind == TYPE_STRUCT && ((TypeStruct *)lhs_type)->node->is_union) {
        TypeStruct    *union_type = (TypeStruct *)lhs_type;
        AstIdentifier *variant    = union_variant(union_type, literal->identifier->name);
        if (variant == NULL) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "'%s' is not a variant of %s", literal->identifier->name, type_to_str(lhs_type));
            return NULL;
        }
        if (variant->type->kind != TYPE_VOID) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "The variant '%s' needs a value", variant->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "e.g %s{%s: ...}", type_to_str(lhs_type), variant->name);
            return NULL;
        }
        index_identifier_use((Ast *)literal, variant);
        AstStructLiteral *value = make_union_literal(typer, union_type, variant, (Ast *)literal);
        Type *type = check_expression(typer, (AstExpr *)value, lhs_type);
        if (!type) return NULL;
        literal->head.replacement = (AstExpr *)value;
        return type;
    }

    if (literal->explicit_type) {
        // A value of an anonymous enum e.g enum { open, closed }.open
        Type *resolved = resolve_type(typer, literal->explicit_type);
        if (!resolved) return NULL;
        literal->explicit_type = resolved;
        lhs_type = resolved;
    }

    if (lhs_type == NULL || lhs_type->kind != TYPE_ENUM) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Couldn't infer type of enum value from the context");
        return NULL;
    }

    TypeEnum *enum_defn = (TypeEnum *)(lhs_type);
    char     *enum_name = literal->identifier->name;


    AstEnumerator *found = find_enum_member(enum_defn->node, enum_name);
    if (!found) {
        // A group of values, e.g the .expr of 'c.kind == .expr'
        AstEnumerator *group = find_enum_group(enum_defn->node, enum_name);
        if (group) {
            if (!typer->allow_enum_group) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "'.%s' is a group of values of '%s', not one value", enum_name, enum_defn->identifier->name);
                report_error_ast(typer->parser, LABEL_HINT, NULL, "It is for == and != and the cases of a switch, e.g x.kind == .%s", enum_name);
                return NULL;
            }
            literal->enum_member = group;
            index_enumerator_use(literal->identifier && literal->identifier->head.start.line > 0 ? (Ast *)literal->identifier : (Ast *)literal, group);
            return (Type *)enum_defn;
        }

        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "'%s' is not a member of enum '%s'", enum_name, enum_defn->identifier->name);

        if (enum_defn->node->enumerators.count <= 5) {
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(enum_defn), "Here is the definition of '%s'", enum_defn->identifier->name);
        }

        return NULL;
    }

    // An enum declared later or in another file is checked now, e.g for the default value of a member 'style: Style = .plain;'
    if (!(found->head.flags & AST_FLAG_IS_TYPE_CHECKED) && !enum_defn->node->is_being_checked) {
        Typer saved_state = *typer;
        typer->current_file  = enum_defn->node->head.file ? enum_defn->node->head.file : typer->current_file;
        typer->current_scope = enum_defn->identifier->scope ? enum_defn->identifier->scope : typer->current_scope;
        Type *ok = check_enum_defn(typer, enum_defn->node);
        typer_restore_state(typer, saved_state);
        if (!ok) return NULL;
    }

    if (!(found->head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Enum member used before being declared", enum_name, enum_defn->identifier->name);
        return NULL;
    }

    literal->enum_member = found;
    index_enumerator_use(literal->identifier && literal->identifier->head.start.line > 0 ? (Ast *)literal->identifier : (Ast *)literal, found);

    return lhs_type;
}

//
// Collection protocol
//
// The syntax for collections works for any struct that has these methods, so collections like List and Map are written in Saad:
//
//   c[k]                    c.index(k) if c has it and c[k] is read, otherwise *c.indexRef(k)
//   c[k] = v, &c[k], ...    *c.indexRef(k)
//   for x in c              for x in c.elements(), where elements() returns a slice
//   c where a []T is wanted c.elements()
//   [a, b, c]               c.reserve(3), c.add(a), c.add(b), ... when a collection type is wanted
//   [k1: v1, k2: v2]        c.reserve(2), c.set(k1, v1), ... The type is Map<K, V> from the standard library if no collection type is wanted
//

// Finds a method on a struct, also on the generic struct of an instance
AstIdentifier *find_method(TypeStruct *struct_type, char *name) {
    AstIdentifier *method = get_struct_method(struct_type->node, name);
    if (!method && struct_type->node->generic_struct) {
        method = get_struct_method(struct_type->node->generic_struct, name);
    }
    return method;
}

// Makes the AST of a call 'receiver.name(args...)', as if it was written where the receiver is
AstFunctionCall *generate_method_call(Typer *typer, AstExpr *receiver, char *name, AstExpr **args, int arg_count) {
    Parser *parser = typer->parser;

    AstLiteral *method_name = ast_allocate(parser, sizeof(AstLiteral));
    method_name->head.head      = receiver->head;
    method_name->head.head.kind = AST_LITERAL;
    method_name->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    method_name->kind           = LITERAL_IDENTIFIER;
    method_name->as.value.identifier.name   = name;
    method_name->as.value.identifier.length = (int)strlen(name);

    AstMemberAccess *ma = ast_allocate(parser, sizeof(AstMemberAccess));
    ma->head.head       = receiver->head;
    ma->head.head.kind  = AST_MEMBER_ACCESS;
    ma->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    ma->left            = receiver;
    ma->right           = (AstExpr *)method_name;

    AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
    call->head.head       = receiver->head;
    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    call->expression      = (AstExpr *)ma;
    call->arguments       = da_init(arg_count > 0 ? arg_count : 1, sizeof(AstArgument *));
    call->paren_start_token.start = receiver->head.end;
    call->paren_start_token.end   = receiver->head.end;
    for (int i = 0; i < arg_count; i++) {
        AstArgument *arg = generate_argument_from_expr(typer, args[i]);
        da_append(&call->arguments, arg);
    }
    return call;
}

// c[k] on a collection
Type *check_collection_index(Typer *typer, AstArrayAccess *array_ac, TypeStruct *collection, bool place) {
    AstIdentifier *index     = find_method(collection, "index");
    AstIdentifier *index_ref = find_method(collection, "indexRef");

    if (!index && !index_ref) {
        report_error_range(typer->parser, array_ac->left->head.start, array_ac->open_bracket.start, "Cannot index into expression of type %s", type_to_str((Type *)collection));
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Give %s a method 'index :: method (key: K) -> V' to read with c[k], or 'indexRef :: method (key: K) -> *V' to also change c[k], which makes it an Indexable<K, V>", collection->head.name);
        return NULL;
    }
    if (place && !index_ref) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)array_ac, "Cannot change %s[...], as %s only has an 'index' method to read it", collection->head.name, collection->head.name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Give it a method 'indexRef :: method (key: K) -> *V' to be able to change c[k]");
        return NULL;
    }

    bool use_ref = place || !index;
    AstFunctionCall *call = generate_method_call(typer, array_ac->left, use_ref ? "indexRef" : "index", &array_ac->index_expr, 1);

    AstExpr *replacement = (AstExpr *)call;
    if (use_ref) {
        AstUnary *deref        = ast_allocate(typer->parser, sizeof(AstUnary));
        deref->head.head       = array_ac->head.head;
        deref->head.head.kind  = AST_UNARY;
        deref->head.head.flags = AST_FLAG_COMPILER_GENERATED;
        deref->operator        = OP_POINTER_DEREFERENCE;
        deref->expr            = (AstExpr *)call;
        replacement = (AstExpr *)deref;
    }

    Type *type = check_expression(typer, replacement, NULL);
    if (!type) return NULL;

    array_ac->head.replacement = replacement;
    return type;
}

// If the type implements Iterable<T> of the prelude, so that 'for x in c' goes through its elements(), e.g a List, or a
// struct with @implements(Iterable<T>). An Iterable<T> or Sequence<T> itself is iterable too. The call c.elements() is
// to the method of the type, so it is static, except for an interface value
static bool is_iterable(Typer *typer, TypeStruct *type) {
    if (implements_collection_interface(typer, type, "Iterable")) return true;
    if (!type->node->is_interface) return false;
    AstStruct *node = type->node->generic_struct ? type->node->generic_struct : type->node;
    if (node->head.file == NULL || !typer->parser->collections_path || !is_collections_file(typer->parser, node->head.file->absolute_path)) return false;
    return strcmp(node->identifier->name, "Iterable") == 0 || strcmp(node->identifier->name, "Sequence") == 0;
}

// Returns the call c.elements() if 'expr' is a collection and its elements are wanted as the slice 'wanted', otherwise NULL
AstExpr *collection_as_slice(Typer *typer, AstExpr *expr, Type *wanted) {
    if (expr->type == NULL || expr->type->kind != TYPE_STRUCT) return NULL;
    if (wanted && !(wanted->kind == TYPE_ARRAY && ((TypeArray *)wanted)->array_kind == ARRAY_SLICE) && wanted->kind != TYPE_ANY) return NULL;
    // A Map is an any as itself, not as its entries, so print and json see a map e.g ["a": 1]
    if (wanted && wanted->kind == TYPE_ANY && is_standard_collection(expr->type, "Map")) return NULL;
    if (!is_iterable(typer, (TypeStruct *)expr->type)) return NULL;

    AstFunctionCall *call = generate_method_call(typer, expr, "elements", NULL, 0);
    Type *type = check_expression(typer, (AstExpr *)call, NULL);
    if (!type) return NULL;
    if (wanted && wanted->kind != TYPE_ANY && !types_are_equal(wanted, type)) return NULL;
    return (AstExpr *)call;
}

// Returns an instance of a collection from the standard library e.g Map<string, int>
TypeStruct *instantiate_standard_collection(Typer *typer, char *name, Type *arg0, Type *arg1, Ast *site) {
    Parser *parser = typer->parser;
    if (parser->collections_ns == NULL) {
        report_error_ast(parser, LABEL_ERROR, site, "Compiler Error: The standard collections are not loaded");
        return NULL;
    }

    TypeGenericInstance *instance = type_alloc(&parser->type_table, sizeof(TypeGenericInstance));
    instance->head.head      = *site;
    instance->head.head.kind = AST_TYPE;
    instance->head.kind      = TYPE_GENERIC_INSTANCE;
    instance->head.name      = name;
    instance->is_standard    = true;
    instance->type_args      = da_init(2, sizeof(Type *));
    da_append(&instance->type_args, arg0);
    if (arg1) da_append(&instance->type_args, arg1);

    return instantiate_generic_struct(typer, instance);
}

// [a, b, c] or [k: v, ...] as a collection, built in a hidden local by calling the collection's add() or set() method for each element
Type *check_collection_literal(Typer *typer, AstArrayLiteral *lit, TypeStruct *collection) {
    Parser *parser = typer->parser;

    if (typer->enclosing_function == NULL) {
        if (typer->checking_member_default) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)lit, "The default value of a struct member cannot be a collection literal yet");
            report_error_ast(parser, LABEL_HINT, NULL, "Leave the default out to start with an empty collection");
            return NULL;
        }
        report_error_ast(parser, LABEL_ERROR, (Ast *)lit, "Collection literals can only be used inside functions");
        return NULL;
    }

    if (collection == NULL) {
        // A map literal without a wanted type is a Map<K, V> from the standard library, with K and V from the first entry
        if (lit->keys.count == 0) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)lit, "Cannot infer the type of the empty map literal [:]");
            report_error_ast(parser, LABEL_HINT, NULL, "Give the variable a type e.g ages: Map<string, int> = [:];");
            return NULL;
        }

        Type *key_type   = check_expression(typer, ((AstExpr **)lit->keys.items)[0], NULL);
        Type *value_type = check_expression(typer, ((AstExpr **)lit->expressions.items)[0], NULL);
        if (!key_type || !value_type) return NULL;
        if (is_untyped_type(key_type))   key_type   = solidify_untyped_type(key_type);
        if (is_untyped_type(value_type)) value_type = solidify_untyped_type(value_type);

        collection = instantiate_standard_collection(typer, "Map", key_type, value_type, (Ast *)lit);
        if (!collection) return NULL;
    }

    char *add_name = lit->is_map_literal ? "set" : "add";
    if (!find_method(collection, add_name)) {
        if (lit->is_map_literal) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)lit, "A map literal cannot be a %s", type_to_str((Type *)collection));
            report_error_ast(parser, LABEL_HINT, NULL, "Give %s a method 'set :: method * (key: K, value: V)' to be able to make it from a literal like [k: v]", collection->head.name);
        } else {
            report_error_ast(parser, LABEL_ERROR, (Ast *)lit, "An array literal cannot be a %s", type_to_str((Type *)collection));
            report_error_ast(parser, LABEL_HINT, NULL, "Give %s a method 'add :: method * (value: T)' to be able to make it from a literal like [a, b, c]", collection->head.name);
        }
        return NULL;
    }

    // The hidden local holding the collection
    char *name = malloc(32);
    snprintf(name, 32, "$collection%d", typer->next_hidden_local_id++);

    AstIdentifier *ident = ast_allocate(parser, sizeof(AstIdentifier));
    ident->head.kind  = AST_IDENTIFIER;
    ident->head.file  = lit->head.head.file;
    ident->head.start = lit->head.head.start;
    ident->head.end   = lit->head.head.start;
    ident->name       = name;
    ident->type       = (Type *)collection;
    ident->scope      = typer->current_scope;
    ident->flags      = IDENTIFIER_IS_RESOLVED;

    AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind  = AST_DECLARATION;
    decl->head.file  = lit->head.head.file;
    decl->head.start = lit->head.head.start;
    decl->head.end   = lit->head.head.start;
    decl->head.flags = AST_FLAG_COMPILER_GENERATED | AST_FLAG_IS_TYPE_CHECKED;
    decl->idents     = da_init(1, sizeof(AstIdentifier *));
    decl->values     = da_init(1, sizeof(AstExpr *));
    decl->type       = (Type *)collection;
    decl->flags      = DECLARATION_TYPED_NO_EXPR | DECLARATION_IS_COMPILER_GENERATED;
    da_append(&decl->idents, ident);
    ident->decl = decl;
    da_append(&typer->current_scope->identifiers, ident);

    AstLiteral *value = ast_allocate(parser, sizeof(AstLiteral));
    value->head.head      = lit->head.head;
    value->head.head.kind = AST_LITERAL;
    value->head.head.start = lit->head.head.start;
    value->head.head.end   = lit->head.head.start;
    value->kind           = LITERAL_IDENTIFIER;
    value->as.value.identifier.name   = name;
    value->as.value.identifier.length = (int)strlen(name);

    lit->collection_decl  = decl;
    lit->collection_value = (AstExpr *)value;
    lit->collection_calls = da_init(lit->expressions.count + 1, sizeof(AstFunctionCall *));

    Type *type = check_expression(typer, (AstExpr *)value, NULL);
    if (!type) return NULL;

    if (lit->expressions.count > 0 && find_method(collection, "reserve")) {
        AstLiteral *count = ast_allocate(parser, sizeof(AstLiteral));
        count->head.head      = lit->head.head;
        count->head.head.kind = AST_LITERAL;
        count->kind           = LITERAL_INTEGER;
        count->as.value.integer = lit->expressions.count;

        AstExpr *args[1] = { (AstExpr *)count };
        AstFunctionCall *call = generate_method_call(typer, (AstExpr *)value, "reserve", args, 1);
        if (!check_expression(typer, (AstExpr *)call, NULL)) return NULL;
        da_append(&lit->collection_calls, call);
    }

    for (int i = 0; i < lit->expressions.count; i++) {
        AstExpr *element = ((AstExpr **)lit->expressions.items)[i];

        AstFunctionCall *call = NULL;
        if (lit->is_map_literal) {
            AstExpr *args[2] = { ((AstExpr **)lit->keys.items)[i], element };
            call = generate_method_call(typer, (AstExpr *)value, "set", args, 2);
        } else {
            AstExpr *args[1] = { element };
            call = generate_method_call(typer, (AstExpr *)value, "add", args, 1);
        }
        if (!check_expression(typer, (AstExpr *)call, NULL)) return NULL;
        da_append(&lit->collection_calls, call);
    }

    return (Type *)collection;
}

Type *check_array_literal(Typer *typer, AstArrayLiteral *array_lit, Type *ctx_type) {
    if (ctx_type && ctx_type->kind == TYPE_ANY) {
        // Strip the context type
        ctx_type = NULL;
    }

    // A literal of a collection type e.g 'xs: [..]int = [1, 2, 3];' or 'ages: Map<string, int> = ["alice": 31];'
    if (ctx_type && ctx_type->kind == TYPE_STRUCT) {
        return check_collection_literal(typer, array_lit, (TypeStruct *)ctx_type);
    }
    if (array_lit->is_map_literal) {
        return check_collection_literal(typer, array_lit, NULL);
    }

    if(ctx_type && ctx_type->kind != TYPE_ARRAY) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(array_lit), "Expected expression to have type %s", type_to_str(ctx_type));
        return NULL;
    }

    if (ctx_type && array_lit->expressions.count == 0) {
        // Don't bother type the empty array
        return ctx_type;
    }

    TypeArray *array = (TypeArray *) ctx_type;
    bool infer_type_from_first_element = ctx_type == NULL;
    int checked_without_type = 0;   // The elements that were checked to find the type of the elements

    if (infer_type_from_first_element) {

        if (array_lit->expressions.count == 0) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(array_lit), "Couldn't infer type of array literal from the context as it didn't contain any elements");
            return NULL;
        }
        
        // The type of the elements is the type of the first one that has a type, e.g u32 of
        // [0xdeadbeef as u32, 0xfefefe, 0xcecece]. The untyped numbers around it get that type. When none has one,
        // it is the type of the untyped numbers, a float when one of them is
        Type *first_element_type = NULL;
        Type *untyped = NULL;
        for (int i = 0; i < array_lit->expressions.count; i++) {
            Type *type = check_expression(typer, ((AstExpr **)(array_lit->expressions.items))[i], NULL);
            if (!type) return NULL;
            checked_without_type = i + 1;
            if (!is_untyped_type(type)) {
                first_element_type = type;
                break;
            }
            if (untyped == NULL || type->kind == TYPE_FLOAT) untyped = type;
        }
        if (first_element_type == NULL) {
            // Solidify the type so we don't get arrays of untyped integers for example
            first_element_type = solidify_untyped_type(untyped);
        }

        TypeStruct *struct_defn = generate_struct_type_with_data_and_count(typer->parser, first_element_type, "Array");

        array = ast_allocate(typer->parser, sizeof(TypeArray));
        array->head.head.kind  = AST_TYPE;
        array->head.head.start = array_lit->head.head.start;
        array->head.head.end   = array_lit->head.head.end;
        array->head.kind       = TYPE_ARRAY;
        array->array_kind      = ARRAY_FIXED;
        array->elem_type       = first_element_type;
        array->struct_defn     = struct_defn;
        array->capacity_expr   = NULL;
        array->capacity        = array_lit->expressions.count;
        array->count           = array_lit->expressions.count;
    } else {

        // We inherit the array type from the context type

        if (array->array_kind == ARRAY_FIXED) {
            if (array_lit->expressions.count > array->capacity) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(array_lit), "Trying to assign %d elements to array with size %d", array_lit->expressions.count, array->capacity);
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(array->capacity_expr), "Here is the specified size of that array");
                return NULL;
            }
        }
    }

    // Typecheck each of the expressions
    for (int i = 0; i < array_lit->expressions.count; i++) {
        AstExpr **expr_ptr = &((AstExpr **)(array_lit->expressions.items))[i];
        AstExpr *expr = ((AstExpr **)(array_lit->expressions.items))[i];

        bool ok = leads_to_integer_overflow(typer, array->elem_type, expr);
        if (!ok) return NULL;

        // The element that gave the type was checked already. The untyped ones before it get the type now
        bool gave_type = infer_type_from_first_element && i == checked_without_type - 1 && !is_untyped_type(expr->type);
        if (gave_type) continue;
        if (infer_type_from_first_element && i < checked_without_type && is_untyped_type(expr->type)) {
            expr->head.flags &= ~AST_FLAG_IS_TYPE_CHECKED;
        }

        Type *resolved = check_expression(typer, expr, array->elem_type);
        if (!resolved) return NULL;
        if (is_untyped_type(resolved) && (resolved->kind == TYPE_INTEGER || resolved->kind == TYPE_FLOAT) &&
            (array->elem_type->kind == TYPE_INTEGER || array->elem_type->kind == TYPE_FLOAT)) {
            if (resolved->kind == TYPE_FLOAT && array->elem_type->kind == TYPE_INTEGER) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(expr), "Expected element to have type %s, but element is a float", type_to_str(array->elem_type));
                return NULL;
            }
            expr->type = array->elem_type;   // An untyped number, e.g a constant, becomes the type of the elements
        }

        if (array->elem_type->kind == TYPE_ANY && expr->type->kind != TYPE_ANY) {
            // Insert an any cast
            AstCast *any_cast = generate_cast_to_any(typer, expr);
            if (!any_cast) return NULL;
            *expr_ptr = (AstExpr *) any_cast;
            expr = (AstExpr *) any_cast;
        }

        if (!types_are_equal(array->elem_type, expr->type)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(expr), "Expected element to have type %s, but element is of type %s", type_to_str(array->elem_type), type_to_str(expr->type));
            return NULL;
        }
    }

    // Size the array literal
    switch (array->array_kind) {
    case ARRAY_FIXED: {
        // An enum that isn't checked yet has no size, e.g one in another file that is checked later, whose values the
        // elements are: Kinds :: [Kind.car, Kind.bus]
        Type *sized_by = array->elem_type;
        while (sized_by->kind == TYPE_ARRAY && ((TypeArray *)sized_by)->array_kind == ARRAY_FIXED) sized_by = ((TypeArray *)sized_by)->elem_type;
        if (sized_by->kind == TYPE_ENUM && ((TypeEnum *)sized_by)->node && !(((TypeEnum *)sized_by)->node->head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
            Typer current_state = *typer;
            Type *ok = check_enum_defn(typer, ((TypeEnum *)sized_by)->node);
            typer_restore_state(typer, current_state);
            if (!ok) return NULL;
            resize_fixed_array(array->elem_type);
        }
        array->head.size = array->capacity * array->elem_type->size;

        // No space is reserved other than the variable itself
        break;
    }
    case ARRAY_SLICE: {
        array->count     = array_lit->expressions.count;
        array->capacity  = 0;
        array->head.size = 16;

        // Reserve space for the underlying array + slice type
        reserve_local_storage(typer->enclosing_function, array->count * array->elem_type->size);
        reserve_temporary_storage(typer->enclosing_function, 16);

        break;
    }
    case ARRAY_DYNAMIC: {
        array->count     = array_lit->expressions.count;
        array->capacity  = round_up_to_nearest_power_of_two(array_lit->expressions.count);
        array->head.size = 24;

        // Reserve space for the dynamic array type + pointer to malloced array
        reserve_temporary_storage(typer->enclosing_function, 24);
        reserve_temporary_storage(typer->enclosing_function, 8);

        break;
    }
    }

    array->node = array_lit;

    return (Type *)(array);
}

Type *check_array_access(Typer *typer, AstArrayAccess *array_ac) {
    bool place = typer->current_place;

    typer->checking_place = place;
    Type *type_being_accessed = check_expression(typer, array_ac->left, NULL);
    if (!type_being_accessed) return NULL;

    if (type_being_accessed->kind == TYPE_STRUCT) {
        return check_collection_index(typer, array_ac, (TypeStruct *)type_being_accessed, place);
    }

    if (type_being_accessed->kind != TYPE_ARRAY && type_being_accessed->kind != TYPE_POINTER && type_being_accessed->kind != TYPE_VARIADIC && type_being_accessed->kind != TYPE_STRING) {
        report_error_range(typer->parser, array_ac->left->head.start, array_ac->open_bracket.start, "Cannot index into expression of type %s", type_to_str(type_being_accessed));
        return NULL;
    }

    Type *elem_type = NULL;

    if (type_being_accessed->kind == TYPE_ARRAY) {
        TypeArray *type_array = (TypeArray *) type_being_accessed;

        elem_type = type_array->elem_type;
    }

    if (type_being_accessed->kind == TYPE_VARIADIC) {
        // Treat the variadic as a slice
        TypeVariadic *variadic = (TypeVariadic *) type_being_accessed;
        array_ac->left->type = (Type *) variadic->slice;

        elem_type = variadic->type;
    }

    if (type_being_accessed->kind == TYPE_STRING) {
        array_ac->left->type = (Type *) type_defn_string_as_slice;
        elem_type = primitive_type(PRIMITIVE_CHAR);
    }

    if (type_being_accessed->kind == TYPE_POINTER) {
        // Treat the pointer as an array
        // @Note: We create a new array type from the pointer so they
        // are effectively treated the same
        //
        TypePointer *ptr = (TypePointer *)type_being_accessed;

        TypeStruct *struct_defn = generate_struct_type_with_data_and_count(typer->parser, ptr->pointer_to, "Array");

        TypeArray *array = ast_allocate(typer->parser, sizeof(TypeArray));
        array->head.head.kind  = AST_TYPE;
        array->head.head.start = array_ac->left->head.start;
        array->head.head.end   = array_ac->left->head.end;
        array->head.kind       = TYPE_ARRAY;
        array->array_kind      = ARRAY_SLICE;
        array->elem_type       = ptr->pointer_to;
        array->struct_defn     = struct_defn;
        array->capacity_expr   = NULL;
        array->capacity        = 0;
        array->count           = 0;

        // The left keeps its own type when its type is what it reads: e.g the p[k] of p[k][j], a **T, is a *T of 8 bytes
        if (array_ac->left->head.kind != AST_ARRAY_ACCESS) array_ac->left->type = (Type *) array;
        array_ac->head.head.flags |= AST_FLAG_IS_ARRAY_INDEX_INTO_POINTER;

        elem_type = ptr->pointer_to;
    }

    Type *index_expr_type = check_expression(typer, array_ac->index_expr, primitive_type(PRIMITIVE_I64));
    if (!index_expr_type) return NULL;

    if (index_expr_type->kind != TYPE_INTEGER && index_expr_type->kind != TYPE_ENUM) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(array_ac->index_expr), "Array index must be an integer or enum type, got type %s", type_to_str(index_expr_type));
        return NULL;
    }

    // Reserve temporary space for the array literal if its
    // used in a quick array lookup like:  [1, 2, 3][0];
    if (array_ac->left->head.kind == AST_ARRAY_LITERAL) {
        reserve_temporary_storage(typer->enclosing_function, array_ac->left->type->size);
    }

    return elem_type;
}

// The type of a value, without the untyped of a literal, e.g int of typeof(1)
static Type *typeof_type(Type *type) {
    if (type && type->kind == TYPE_INTEGER && ((TypePrimitive *)type)->kind == PRIMITIVE_UNTYPED_INT)   return primitive_type(PRIMITIVE_INT);
    if (type && type->kind == TYPE_FLOAT   && ((TypePrimitive *)type)->kind == PRIMITIVE_UNTYPED_FLOAT) return primitive_type(PRIMITIVE_FLOAT);
    return type;
}

// The type typeof(expr) is of: of a type name, the type itself (typeof(User) is User, not *Type), else the type of the value
static Type *typeof_operand_type(AstExpr *expr, Type *expr_type) {
    AstExpr *value = expr->replacement ? expr->replacement : expr;
    if (value->head.kind == AST_TYPE_VALUE && (((AstTypeValue *)value)->is_name || expr->head.kind == AST_LITERAL)) return ((AstTypeValue *)value)->type;
    return typeof_type(expr_type);
}

// typeof(x): the type of x as a value, its *Type, e.g typeof(x).name or typeof(x) == int
Type *check_typeof(Typer *typer, AstTypeof *ast_typeof) {
    Type *expr_type = check_expression(typer, ast_typeof->expr, NULL);
    if (!expr_type) return NULL;

    AstExpr *value = make_type_value(typer, typeof_operand_type(ast_typeof->expr, expr_type), (Ast *)ast_typeof);
    ast_typeof->head.replacement = value;
    return value->type;
}

Type *check_sizeof(Typer *typer, AstSizeof *ast_sizeof) {
    Type *resolved_type = resolve_type(typer, ast_sizeof->type);
    if (!resolved_type) return NULL;

    ast_sizeof->type = resolved_type;

    return primitive_type(PRIMITIVE_INT);
}

// The results of a call without its error, which is thrown, e.g (string, bool) of 'v, found := f()' of
// (string, bool, error). NULL when the last result isn't an error
Type *throw_error_result(Typer *typer, AstFunctionCall *call, TypeTuple *tuple) {
    Type *last = tuple->types.count >= 2 ? ((Type **)tuple->types.items)[tuple->types.count - 1] : NULL;
    if (!last || !is_error_type(typer, last)) return NULL;
    call->results = (Type *)tuple;
    call->head.head.flags |= AST_FLAG_THROWS_ON_ERROR;
    call->head.type = NULL;
    if (tuple->types.count == 2) return ((Type **)tuple->types.items)[0];
    TypeTuple *rest = type_alloc(&typer->parser->type_table, sizeof(TypeTuple));
    *rest = *tuple;
    rest->types = da_init(tuple->types.count, sizeof(Type *));
    for (int i = 0; i < tuple->types.count - 1; i++) da_append(&rest->types, ((Type **)tuple->types.items)[i]);
    return (Type *)rest;
}

// 'default': the value a variable of the wanted type starts with, e.g 0, null, an empty string, the first value of an enum
// without 0, a struct with the default values of its members, or an any that holds nothing (its type is null). The type
// comes from where it is written
static Type *check_default_value(Typer *typer, AstExpr *expr, Type *ctx_type) {
    if (ctx_type == NULL || ctx_type->kind == TYPE_VOID || is_untyped_type(ctx_type) || ctx_type->kind == TYPE_VARIADIC) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "'default' needs a type from where it is written");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "e.g 'x: Status = default;', 'return default, err;' or 'f(default)'");
        return NULL;
    }
    if (ctx_type->kind == TYPE_TUPLE) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "'default' is one value, and %s is several", type_to_str(ctx_type));
        return NULL;
    }
    return ctx_type;
}

Type *check_expression(Typer *typer, AstExpr *expr, Type *ctx_type) {
    Type *result = NULL;
    bool wants_all_results = typer->wants_all_results; // Only for this expression, not the ones in it
    typer->wants_all_results = false;

    // default has the type that is wanted, also an optional, whose default is empty
    if (expr->head.kind == AST_DEFAULT_VALUE) {
        result = check_default_value(typer, expr, ctx_type);
        if (!result) return NULL;
        expr->type = result;
        return result;
    }

    // Where a ?T is wanted, a T is wanted too, e.g the struct literal in 'p: ?Point = {1, 2}'
    if (ctx_type && is_optional_type(ctx_type)) ctx_type = optional_inner_type(ctx_type);

    if (expr->head.kind == AST_OPTIONAL_VALUE || expr->head.kind == AST_OPTIONAL_CHAIN) return expr->type; // Made checked by check_optional_chain()
    if (expr->head.flags & AST_FLAG_OPERAND_CHECKED) return expr->type; // An operand of an operator of the program, checked before its call was made

    // Only a type name on the left of a member access is the type, e.g Color.red. Anywhere below it, it is a value
    bool as_type_base = typer->type_name_as_base;
    typer->type_name_as_base = false;
    if (expr->head.kind == AST_LITERAL || expr->head.kind == AST_MEMBER_ACCESS) typer->type_name_as_base = as_type_base;

    // Only array and member accesses care about being used as a place. Everything below them is checked as a value, unless they say otherwise
    typer->current_place  = typer->checking_place;
    typer->checking_place = false;

    if      (expr->head.kind == AST_LITERAL)        result = check_literal(typer, (AstLiteral *)(expr), ctx_type);
    else if (expr->head.kind == AST_BINARY)         result = check_binary(typer, (AstBinary *)(expr), ctx_type);
    else if (expr->head.kind == AST_UNARY)          result = check_unary(typer, (AstUnary *)(expr), ctx_type);
    else if (expr->head.kind == AST_CAST) {
        ((AstCast *)expr)->with_ok = wants_all_results;   // c, ok := s as *Circle
        result = check_cast(typer, (AstCast *)(expr), ctx_type);
    }
    else if (expr->head.kind == AST_FUNCTION_CALL) {
        typer->call_result_type = ctx_type;
        result = check_function_call(typer, (AstFunctionCall *)(expr));
        typer->call_result_type = NULL;
        if (result && !check_closures_for_c(typer, (AstFunctionCall *)expr)) return NULL;
    }
    else if (expr->head.kind == AST_RUN)            result = check_run(typer, (AstRun *)(expr));
    else if (expr->head.kind == AST_TYPE_VALUE)     result = check_type_value(typer, (AstTypeValue *)(expr));
    else if (expr->head.kind == AST_INSERT)         result = check_insert(typer, (AstInsert *)(expr), ctx_type);
    else if (expr->head.kind == AST_FUNCTION_DEFN)  result = check_lambda_expression(typer, (AstFunctionDefn *)(expr), ctx_type);
    else if (expr->head.kind == AST_STRUCT_LITERAL) result = check_struct_literal(typer, (AstStructLiteral *)(expr), ctx_type);
    else if (expr->head.kind == AST_SWITCH) result = check_switch_expression(typer, (AstSwitch *)(expr), ctx_type);
    else if (expr->head.kind == AST_ARRAY_LITERAL)  result = check_array_literal(typer, (AstArrayLiteral *)(expr), ctx_type);
    else if (expr->head.kind == AST_ENUM_LITERAL)   result = check_enum_literal(typer, (AstEnumLiteral *)(expr), ctx_type);
    else if (expr->head.kind == AST_MEMBER_ACCESS)  result = check_member_access(typer, (AstMemberAccess *)(expr));
    else if (expr->head.kind == AST_ARRAY_ACCESS)   result = check_array_access(typer, (AstArrayAccess *)(expr));
    else if (expr->head.kind == AST_TYPEOF)         result = check_typeof(typer, (AstTypeof *)(expr));
    else if (expr->head.kind == AST_SIZEOF)         result = check_sizeof(typer, (AstSizeof *)(expr));
    else if (expr->head.kind == AST_RANGE_EXPR)     result = primitive_type(PRIMITIVE_I64); // @Investigate - Shouldn't this be checked for both sides being integers???
    else if (expr->head.kind == AST_SEMICOLON_EXPR) result = primitive_type(PRIMITIVE_VOID);
    else {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)expr, "Compiler Error: Unhandled expression '%s' in check_expression()", ast_to_str((Ast *)expr));
        return NULL;
    }

    if (result == NULL) {
        return NULL;
    }

    // In an expression tree, a call that gives a value and an error is its value, e.g the i64 of a.posts().count() or
    // the *Author of p.author(): the tree is made into SQL, where it is a subquery or a join, and isn't run
    bool in_tree = typer->enclosing_function && typer->enclosing_function->is_code_lambda;
    if (expr->head.kind == AST_FUNCTION_CALL && result->kind == TYPE_TUPLE && !in_tree && !wants_all_results) {
        // A call whose error isn't taken throws it, e.g 'text := os.readFile(path);' of (string, error)
        Type *rest = throw_error_result(typer, (AstFunctionCall *)expr, (TypeTuple *)result);
        if (rest) result = rest;
    }
    if (expr->head.kind == AST_FUNCTION_CALL && result->kind == TYPE_TUPLE && in_tree) {
        TypeTuple *tuple = (TypeTuple *)result;
        Type *second = tuple->types.count == 2 ? ((Type **)tuple->types.items)[1] : NULL;
        if (second && (second->kind == TYPE_STRING || is_error_type(typer, second))) {
            result = ((Type **)tuple->types.items)[0];
            expr->head.flags |= AST_FLAG_TREE_VALUE_OF_RESULTS;
            mark_runs_only_as_tree(typer);
        }
    }

    expr->type = result;
    return result;
}

//
// Embedding: a struct member with @embed. Its members and methods can be used on the struct it is in
//

#define EMBED_DEPTH_LIMIT 8

// The struct that an embedded member is, or NULL. A pointer to a struct can be embedded too
static TypeStruct *embedded_struct_of(AstIdentifier *member) {
    if (!(member->flags & IDENTIFIER_IS_EMBEDDED) || member->type == NULL) return NULL;
    Type *type = member->type;
    if (type->kind == TYPE_POINTER) type = ((TypePointer *)type)->pointer_to;
    if (type->kind != TYPE_STRUCT) return NULL;
    return (TypeStruct *)type;
}

static bool struct_has_name(TypeStruct *type, const char *name) {
    AstStruct *node = type->node;
    if (get_struct_member(node, (char *)name)) return true;
    if (get_struct_method(node, (char *)name)) return true;
    if (node->generic_struct && get_struct_method(node->generic_struct, (char *)name)) return true;
    return false;
}

// Finds the embedded members to go through to reach the member or method 'name' of a struct, the fewest first, like Go.
// Gives how many there are in 'path' (0 when no embedded member has it), or -1 when two at the same depth have it
int find_embedded_path(Typer *typer, TypeStruct *type, const char *name, AstIdentifier **path, Ast *site) {
    // The structs at the current depth, and the path to each of them
    typedef struct { TypeStruct *type; AstIdentifier *path[EMBED_DEPTH_LIMIT]; } Level;
    Level *current = calloc(64, sizeof(Level));
    Level *next    = calloc(64, sizeof(Level));
    int current_count = 1, next_count = 0;
    current[0].type = type;

    int found_depth = 0;
    for (int depth = 1; depth <= EMBED_DEPTH_LIMIT && current_count > 0; depth++) {
        int found = 0;
        AstIdentifier *first = NULL, *second = NULL;
        next_count = 0;

        for (int i = 0; i < current_count; i++) {
            DynamicArray members = current[i].type->node->members->identifiers;
            for (int j = 0; j < members.count; j++) {
                AstIdentifier *member = ((AstIdentifier **)members.items)[j];
                TypeStruct *embedded = embedded_struct_of(member);
                if (!embedded || embedded->node->is_union) continue;

                Level level = current[i];
                level.type = embedded;
                level.path[depth - 1] = member;

                if (struct_has_name(embedded, name)) {
                    found += 1;
                    if (found == 1) { first = member; memcpy(path, level.path, sizeof(level.path)); }
                    if (found == 2) second = member;
                } else if (next_count < 64) {
                    next[next_count++] = level;
                }
            }
        }

        if (found > 1) {
            if (site) {
                report_error_ast(typer->parser, LABEL_ERROR, site, "'%s' is in both of the embedded members '%s' and '%s'", name, first->name, second->name);
                report_error_ast(typer->parser, LABEL_HINT, NULL, "Say which one, e.g x.%s.%s", first->name, name);
            }
            free(current); free(next);
            return -1;
        }
        if (found == 1) { found_depth = depth; break; }

        Level *swap = current; current = next; next = swap;
        current_count = next_count;
    }
    free(current); free(next);
    return found_depth;
}

// The member access left.name, as if it was written
static AstExpr *make_member_access_of(Typer *typer, AstExpr *left, char *name) {
    Parser *parser = typer->parser;
    AstLiteral *member = ast_allocate(parser, sizeof(AstLiteral));
    member->head.head       = left->head;
    member->head.head.kind  = AST_LITERAL;
    member->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    member->kind            = LITERAL_IDENTIFIER;
    member->as.value.identifier.name   = name;
    member->as.value.identifier.length = (int)strlen(name);

    AstMemberAccess *ma = ast_allocate(parser, sizeof(AstMemberAccess));
    ma->head.head       = left->head;
    ma->head.head.kind  = AST_MEMBER_ACCESS;
    ma->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    ma->left            = left;
    ma->right           = (AstExpr *)member;
    return (AstExpr *)ma;
}

//
// Interfaces (docs/interfaces.md)
//

bool is_interface_type(Type *type) {
    return type != NULL && type->kind == TYPE_STRUCT && ((TypeStruct *) type)->node->is_interface;
}

// The methods of an interface, in the order of its table: each is the AstFunctionDefn of a method without a body
DynamicArray interface_methods(TypeStruct *interface) {
    AstStruct *node = interface->node->generic_struct ? interface->node->generic_struct : interface->node;
    DynamicArray methods = da_init(4, sizeof(AstFunctionDefn *));
    for (int i = 0; i < node->inside_methods.count; i++) {
        AstDeclaration *decl = ((AstDeclaration **) node->inside_methods.items)[i];
        for (int j = 0; j < decl->values.count; j++) {
            AstExpr *value = ((AstExpr **) decl->values.items)[j];
            if (value->head.kind == AST_FUNCTION_DEFN && ((AstFunctionDefn *) value)->is_interface_method) {
                da_append(&methods, value);
            }
        }
    }
    return methods;
}

// A method of a struct as the function of an instance of the struct: a method of a generic struct is a generic function
// with the type parameters of the struct, so for List<int> it is instantiated with int. Other methods are themselves
AstFunctionDefn *method_of_instance(Typer *typer, AstFunctionDefn *method, TypeStruct *owner, Ast *site) {
    if (!is_generic_function(method)) return method;
    DynamicArray type_args = owner->node->type_args;
    if (owner->node->generic_struct == NULL || type_args.count != method->type_params.count) return NULL; // e.g a method with type parameters of its own
    return instantiate_generic_function(typer, method, type_args, site);
}

// The method of the type that a method of an interface calls, or NULL
AstFunctionDefn *method_for_interface(Typer *typer, Type *type, char *name) {
    TypeStruct *holder = method_holder_of(typer, type);
    if (holder == NULL) return NULL;
    AstIdentifier *ident = find_method(holder, name);
    if (ident == NULL || ident->type == NULL || ident->type->kind != TYPE_FUNCTION) return NULL;
    return method_of_instance(typer, ((TypeFunction *) ident->type)->node, holder, (Ast *) ident);
}

static bool same_types(Type *a, Type *b) {
    return a == b || strcmp(type_identity(a), type_identity(b)) == 0;
}

// Why 'given' can't be the interface, or NULL when it can: a pointer to a value of a type that has each method of the
// interface, with the same parameters and results. The reason is written into 'why' when it is given
const char *interface_mismatch(Typer *typer, TypeStruct *interface, Type *given, char *why, int size) {
    static char none[1];
    if (why == NULL) { why = none; size = 1; }
    const char *iface = interface->head.name;

    Type *type = given;
    bool is_pointer = given->kind == TYPE_POINTER;
    if (is_pointer) type = ((TypePointer *) given)->pointer_to;
    if (typer == NULL || type == NULL || method_holder_of(typer, type) == NULL || is_interface_type(type)) {
        snprintf(why, size, "a %s isn't a %s: only a pointer to a value whose type has the methods of %s is", type_to_str(given), iface, iface);
        return why;
    }

    DynamicArray methods = interface_methods(interface);
    const char *reason = NULL;
    for (int i = 0; i < methods.count && reason == NULL; i++) {
        AstFunctionDefn *wanted = ((AstFunctionDefn **) methods.items)[i];
        char *name = wanted->identifier->name;
        // Of a generic interface, e.g Iterator<int>: the method with the types of the instance
        wanted = method_of_instance(typer, wanted, interface, (Ast *) wanted);
        if (wanted == NULL) {
            snprintf(why, size, "the method '%s' of %s has type parameters of its own, which a method of an interface can't have", name, iface);
            reason = why;
            break;
        }
        AstFunctionDefn *method = method_for_interface(typer, type, name);
        if (method == NULL) {
            snprintf(why, size, "%s isn't a %s: it has no method '%s'", type_to_str(type), iface, name);
            reason = why;
            break;
        }
        if (!check_function_defn(typer, wanted) || !check_function_defn(typer, method)) {
            snprintf(why, size, "%s isn't a %s: its method '%s' has errors", type_to_str(type), iface, name);
            reason = why;
            break;
        }
        // The receiver is a pointer, as the interface calls the method with the pointer it holds
        AstIdentifier *receiver = ((AstIdentifier **) method->parameters.items)[0];
        if (receiver->type->kind != TYPE_POINTER) {
            snprintf(why, size, "the method '%s' of %s takes its receiver by value, but an interface calls it with a pointer: make it '%s :: method (x: *%s ...)', or declare it inside the struct",
                name, type_to_str(type), name, type_to_str(type));
            reason = why;
            break;
        }
        bool same = method->parameters.count == wanted->parameters.count && method->return_types.count == wanted->return_types.count;
        for (int p = 1; same && p < method->parameters.count; p++) {
            AstIdentifier *a = ((AstIdentifier **) method->parameters.items)[p];
            AstIdentifier *b = ((AstIdentifier **) wanted->parameters.items)[p];
            same = same_types(a->type, b->type);
        }
        for (int r = 0; same && r < method->return_types.count; r++) {
            same = same_types(((Type **) method->return_types.items)[r], ((Type **) wanted->return_types.items)[r]);
        }
        if (!same) {
            snprintf(why, size, "%s isn't a %s: its method '%s' is %s, but %s wants %s", type_to_str(type), iface, name,
                type_to_str(method->head.type), iface, type_to_str(wanted->head.type));
            reason = why;
        }
    }
    da_free(&methods);
    if (reason) return reason;

    // What the interfaces it implements require, e.g a Sequence requires what an Iterable does
    if (!interface->node->implemented_known || interface->node->implemented.count > 0) {
        DynamicArray *parents = implemented_interfaces(typer, interface, (Type *)interface);
        for (int i = 0; i < parents->count; i++) {
            const char *inherited = interface_mismatch(typer, ((TypeStruct **)parents->items)[i], given, why, size);
            if (inherited) return inherited;
        }
    }

    if (!is_pointer) {
        snprintf(why, size, "%s isn't a pointer: pass a pointer to it, e.g &x, to share it as a %s", type_to_str(given), iface);
        return why;
    }
    return NULL;
}

// After a type mismatch: why the given type isn't the interface that is wanted, as a hint. For a value that isn't a
// pointer, the hint says to pass its address, e.g &c
// The declaration of a struct or an enum, for a note
static AstIdentifier *declaring_identifier(Type *type) {
    if (type->kind == TYPE_STRUCT) return ((TypeStruct *)type)->identifier;
    if (type->kind == TYPE_ENUM)   return ((TypeEnum *)type)->identifier;
    return NULL;
}

// "Wanted type Point, got type Point" of two types with the same name, e.g a Point of a function and the Point of the file
static void explain_same_names(Typer *typer, Type *wanted, Type *given) {
    if (wanted == NULL || given == NULL || wanted->kind != given->kind) return;
    if (strcmp(type_to_str(wanted), type_to_str(given)) != 0 || strcmp(type_identity(wanted), type_identity(given)) == 0) return;
    AstIdentifier *a = declaring_identifier(wanted), *b = declaring_identifier(given);
    if (a == NULL || b == NULL) return;
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)a, "These are two types named %s. The one that is wanted is declared here", type_to_str(wanted));
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)b, "and the one that is given here");
}

void explain_interface_mismatch(Typer *typer, Type *wanted, Type *given, AstExpr *expr) {
    explain_same_names(typer, wanted, given);
    if (!is_interface_type(wanted) || given == NULL || is_interface_type(given)) return;
    char why[512];
    if (!interface_mismatch(typer, (TypeStruct *) wanted, given, why, sizeof(why))) return;

    // The text of the expression, when it is a short name
    AstFile *file = expr ? expr->head.file : NULL;
    int start = expr ? expr->head.start.input_idx : 0, end = expr ? expr->head.end.input_idx : 0;
    if (given->kind != TYPE_POINTER && file && file->text && end > start && end - start < 40 && end <= (int) strlen(file->text)) {
        char text[48];
        memcpy(text, &file->text[start], end - start);
        text[end - start] = 0;
        if (strchr(text, '\n') == NULL && strstr(why, "isn't a pointer")) {
            snprintf(why, sizeof(why), "%s is a %s, not a pointer: pass &%s to share it as a %s", text, type_to_str(given), text, ((TypeStruct *) wanted)->head.name);
        }
    }
    report_error_ast(typer->parser, LABEL_HINT, NULL, "%s", why);
}

// How far into the struct 'outer' the embedded struct 'inner' is, through embedded members by value, or -1. For *Outer as *Inner
int embedded_offset(TypeStruct *outer, TypeStruct *inner, int depth) {
    if (outer == inner || strcmp(type_identity((Type *)outer), type_identity((Type *)inner)) == 0) return 0;
    if (depth >= EMBED_DEPTH_LIMIT) return -1;
    DynamicArray members = outer->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        if (!(member->flags & IDENTIFIER_IS_EMBEDDED) || member->type == NULL || member->type->kind != TYPE_STRUCT) continue;
        int offset = embedded_offset((TypeStruct *)member->type, inner, depth + 1);
        if (offset >= 0) return member->member_offset + offset;
    }
    return -1;
}

//
// @implements(...): the interfaces a type implements, checked at the declaration, and the methods of the interfaces
// with a body, which are made for each type that implements them (docs/extend_and_implements.md)
//

static AstBlock *binding_scope(Parser *parser, AstBlock *parent, Ast head) {
    AstBlock *scope    = ast_allocate(parser, sizeof(AstBlock));
    memset(scope, 0, sizeof(AstBlock));
    scope->head        = head;
    scope->kind        = BLOCK_IMPERATIVE;
    scope->parent      = parent;
    scope->statements  = da_init(1, sizeof(Ast *));
    scope->identifiers = da_init(2, sizeof(AstIdentifier *));
    scope->enclosing_function = parent ? parent->enclosing_function : NULL;
    return scope;
}

static void bind_type(Parser *parser, AstBlock *scope, AstIdentifier *like, const char *name, Type *type) {
    AstIdentifier *bound = ast_allocate(parser, sizeof(AstIdentifier));
    if (like) memcpy(bound, like, sizeof(AstIdentifier));
    else {
        memset(bound, 0, sizeof(AstIdentifier));
        bound->head.kind = AST_IDENTIFIER;
        bound->head.file = scope->head.file;
    }
    bound->name   = (char *)name;
    bound->type   = type;
    bound->scope  = scope;
    bound->flags |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_TYPE_ALIAS;
    da_append(&scope->identifiers, bound);
}

// The interfaces of an @implements(...), resolved in 'scope'. Each one must be an interface
static bool resolve_implements(Typer *typer, int token_index, AstFile *file, AstBlock *scope, DynamicArray *out) {
    DynamicArray types = da_init(2, sizeof(Type *));
    if (!reparse_type_list(typer->parser, token_index, scope, file, &types)) return false;

    AstFile  *saved_file  = typer->current_file;
    AstBlock *saved_scope = typer->current_scope;
    typer->current_file  = file;
    typer->current_scope = scope;
    bool ok = true;
    for (int i = 0; i < types.count && ok; i++) {
        Type *type = ((Type **)types.items)[i];
        Type *resolved = resolve_type(typer, type);
        if (!resolved) { ok = false; break; }
        if (!is_interface_type(resolved)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)type, "@implements takes interfaces, and %s isn't one", type_to_str(resolved));
            ok = false;
            break;
        }
        bool seen = false;
        for (int j = 0; j < out->count; j++) {
            if (strcmp(type_identity(((Type **)out->items)[j]), type_identity(resolved)) == 0) seen = true;
        }
        if (!seen) da_append(out, resolved);
    }
    typer->current_file  = saved_file;
    typer->current_scope = saved_scope;
    return ok;
}

// The scope to resolve the @implements(...) of an extend block in, if the block is of the type, or NULL
static AstBlock *extend_scope_for(Typer *typer, AstExtend *extend, TypeStruct *holder) {
    AstFile *file = extend->file;
    if (extend->type_params.count == 0) {
        Type *target = reparse_extend_target(typer->parser, extend, file->scope);
        if (!target) return NULL;
        AstFile  *saved_file  = typer->current_file;
        AstBlock *saved_scope = typer->current_scope;
        typer->current_file  = file;
        typer->current_scope = file->scope;
        TyperState state = save_typer_state(typer);
        diagnostics.muted += 1;
        Type *resolved = resolve_type(typer, target);
        diagnostics.muted -= 1;
        if (!resolved) restore_typer_state(typer, &state);
        typer->current_file  = saved_file;
        typer->current_scope = saved_scope;
        if (!resolved) return NULL;
        TypeStruct *of = resolved->kind == TYPE_STRUCT ? (TypeStruct *)resolved : method_holder_of(typer, resolved);
        return of == holder ? file->scope : NULL;
    }

    // A generic type, e.g extend Grid<T>: of the instances of the generic struct of that name
    AstStruct *generic = holder->node->generic_struct;
    if (generic == NULL || generic->type_params.count != extend->type_params.count) return NULL;
    const char *name = extend->type_name;
    const char *dot  = strrchr(name, '.');
    if (strcmp(dot ? dot + 1 : name, generic->identifier->name) != 0) return NULL;
    if (dot) {
        AstFile *home = generic->head.file;
        if (home == NULL || home->ns == NULL || strncmp(name, home->ns->name, dot - name) != 0 || home->ns->name[dot - name] != 0) return NULL;
    }
    AstBlock *scope = binding_scope(typer->parser, file->scope, extend->extend_token.type ? (Ast){0} : (Ast){0});
    scope->head.file = file;
    for (int i = 0; i < extend->type_params.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)extend->type_params.items)[i];
        bind_type(typer->parser, scope, param, param->name, ((Type **)holder->node->type_args.items)[i]);
    }
    return scope;
}

// A pointer to a value of the type, as an interface holds it
static Type *pointer_to(Typer *typer, Type *type) {
    return (Type *)generate_pointer_to_type(typer->parser, type);
}

// A note for each required method that the type doesn't have, of the interface and those it implements, e.g "Iterable
// requires elements :: () -> []T". The editor's quick fix writes them into the type (lsp/main.sd)
static void note_missing_methods(Typer *typer, Type *self_type, TypeStruct *iface) {
    DynamicArray all = da_init(2, sizeof(TypeStruct *));
    da_append(&all, iface);
    DynamicArray *parents = implemented_interfaces(typer, iface, (Type *)iface);
    for (int i = 0; i < parents->count; i++) da_append(&all, ((TypeStruct **)parents->items)[i]);
    DynamicArray noted = da_init(4, sizeof(char *));

    for (int i = 0; i < all.count; i++) {
        TypeStruct *of = ((TypeStruct **)all.items)[i];
        DynamicArray methods = interface_methods(of);
        for (int j = 0; j < methods.count; j++) {
            AstFunctionDefn *wanted = ((AstFunctionDefn **)methods.items)[j];
            char *name = wanted->identifier->name;
            if (method_for_interface(typer, self_type, name)) continue;
            bool seen = false;
            for (int k = 0; k < noted.count; k++) if (strcmp(((char **)noted.items)[k], name) == 0) seen = true;
            if (seen) continue;
            da_append(&noted, name);

            // The text of the declaration in the interface, e.g 'elements :: () -> []T'
            AstIdentifier *declared = wanted->identifier;
            AstFile *file = declared->head.file;
            if (file == NULL || file->text == NULL) continue;
            int start = declared->head.start.input_idx;
            int end   = start;
            int len   = (int)strlen(file->text);
            while (end < len && file->text[end] != ';' && file->text[end] != '\n') end++;
            AstStruct *node = of->node->generic_struct ? of->node->generic_struct : of->node;
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)declared, "%s requires %.*s", node->identifier->name, end - start, &file->text[start]);
        }
        da_free(&methods);
    }
    da_free(&noted);
    da_free(&all);
}

// Reports it when the type doesn't have what the interfaces of its @implements require
static bool check_implemented(Typer *typer, Type *self_type, DynamicArray *interfaces, int first, Token at) {
    bool ok = true;
    for (int i = first; i < interfaces->count; i++) {
        TypeStruct *iface = ((TypeStruct **)interfaces->items)[i];
        char why[512];
        const char *reason = interface_mismatch(typer, iface, pointer_to(typer, self_type), why, sizeof(why));
        if (reason) {
            report_error_range(typer->parser, at.start, at.end, "%s doesn't implement %s", type_to_str(self_type), type_to_str((Type *)iface));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "%s", reason);
            note_missing_methods(typer, self_type, iface);
            ok = false;
        }
    }
    return ok;
}

// The interfaces the type implements: of its @implements(...), and of the extend blocks of it. Checked the first time
DynamicArray *implemented_interfaces(Typer *typer, TypeStruct *holder, Type *self_type) {
    AstStruct *node = holder->node;
    if (node->implemented_known) return &node->implemented;
    node->implemented_known = true;
    node->implemented = da_init(2, sizeof(TypeStruct *));

    AstStruct *declared = node->generic_struct ? node->generic_struct : node;
    if (node->type_params.count > 0) return &node->implemented;   // Of the generic struct itself: its instances implement them
    if (declared->implements_token_index && node->members) {
        int before = node->implemented.count;
        if (resolve_implements(typer, declared->implements_token_index, declared->head.file, node->members->parent, &node->implemented) && !node->is_interface) {
            check_implemented(typer, self_type, &node->implemented, before, declared->implements_at);
        }
    }
    for (int i = 0; i < typer->parser->implementing_extends.count; i++) {
        AstExtend *extend = ((AstExtend **)typer->parser->implementing_extends.items)[i];
        AstBlock  *scope  = extend_scope_for(typer, extend, holder);
        if (scope == NULL) continue;
        int before = node->implemented.count;
        if (resolve_implements(typer, extend->implements_token_index, extend->file, scope, &node->implemented)) {
            check_implemented(typer, self_type, &node->implemented, before, extend->implements_at);
        }
    }

    // And the interfaces that those implement in turn, after them, so the more specific ones come first, e.g a Sequence
    // is an Iterable too
    for (int i = 0; i < node->implemented.count; i++) {
        TypeStruct *iface = ((TypeStruct **)node->implemented.items)[i];
        DynamicArray *inherited = implemented_interfaces(typer, iface, (Type *)iface);
        for (int j = 0; j < inherited->count; j++) {
            TypeStruct *parent = ((TypeStruct **)inherited->items)[j];
            bool seen = parent == holder;
            for (int k = 0; k < node->implemented.count && !seen; k++) {
                if (strcmp(type_identity(((Type **)node->implemented.items)[k]), type_identity((Type *)parent)) == 0) seen = true;
            }
            if (!seen) da_append(&node->implemented, parent);
        }
    }
    return &node->implemented;
}

// If a value of the interface 'child' is a value of 'parent': child implements parent, and the methods of parent are the
// first of child, in the same order, so the table of a child is one of the parent too
bool is_sub_interface(Typer *typer, TypeStruct *child, TypeStruct *parent) {
    if (typer == NULL) return false;
    DynamicArray *parents = implemented_interfaces(typer, child, (Type *)child);
    bool found = false;
    for (int i = 0; i < parents->count && !found; i++) {
        found = strcmp(type_identity(((Type **)parents->items)[i]), type_identity((Type *)parent)) == 0;
    }
    if (!found) return false;
    DynamicArray a = interface_methods(child), b = interface_methods(parent);
    bool prefix = b.count <= a.count;
    for (int i = 0; prefix && i < b.count; i++) {
        prefix = strcmp(((AstFunctionDefn **)a.items)[i]->identifier->name, ((AstFunctionDefn **)b.items)[i]->identifier->name) == 0;
    }
    da_free(&a); da_free(&b);
    return prefix;
}

// The method of an interface with a body, made for the type, e.g contains of Iterable<int> for a Set<int>
static AstFunctionDefn *make_given_method(Typer *typer, AstFunctionDefn *given, TypeStruct *iface, Type *self_type, TypeStruct *holder) {
    Parser *parser = typer->parser;
    StringBuilder key_sb = sb_init(32);
    sb_append(&key_sb, "%s|%s", type_identity(self_type), type_identity((Type *)iface));
    char *key = sb_to_string(&key_sb);
    for (int i = 0; i < given->instances.count; i++) {
        AstFunctionDefn *existing = ((AstFunctionDefn **)given->instances.items)[i];
        if (strcmp(existing->instance_key, key) == 0) return existing;
    }

    AstBlock *scope = binding_scope(parser, given->body->parent, given->body->head);
    AstStruct *generic = iface->node->generic_struct;
    if (generic) {
        for (int i = 0; i < generic->type_params.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)generic->type_params.items)[i];
            bind_type(parser, scope, param, param->name, ((Type **)iface->node->type_args.items)[i]);
        }
    }
    bind_type(parser, scope, NULL, "Self", self_type);

    AstFunctionDefn *instance = reparse_generic_function(parser, given, scope);
    if (!instance) return NULL;

    StringBuilder name_sb = sb_init(32);
    sb_append(&name_sb, "%s<%s>", given->identifier->name, type_to_str(self_type));

    Type *parsed_type = instance->identifier ? instance->identifier->type : NULL;
    AstIdentifier *ident = ast_allocate(parser, sizeof(AstIdentifier));
    memcpy(ident, given->identifier, sizeof(AstIdentifier));
    ident->type = NULL;
    instance->identifier       = ident;
    instance->generic_function = given;
    instance->is_lambda        = given->is_lambda;
    instance->type_args        = da_init(1, sizeof(Type *));
    instance->instance_name    = sb_to_string(&name_sb);
    instance->instance_key     = key;
    da_append(&given->instances, instance);

    if (instance->type_params.count > 0) instance->method_struct = holder;   // e.g map<U>: generic, made for each U
    if (!register_method(typer, instance, holder)) return NULL;
    if (instance->type_params.count > 0) {
        // A generic function itself, e.g map<U>, checked for each U. check_generic_function_defn gives its signature
        instance->generic_function = NULL;
        ident->type = parsed_type;
        Typer saved = *typer;
        typer->current_file  = given->head.head.file;
        typer->current_scope = scope;
        Type *signature = check_generic_function_defn(typer, instance);
        DynamicArray stack = typer->enclosing_function_stack;
        typer_restore_state(typer, saved);
        typer->enclosing_function_stack = stack;
        if (!signature) return NULL;
        return instance;
    }

    Typer saved_state = *typer;
    typer->current_file        = given->head.head.file;
    typer->current_scope       = scope;
    typer->enclosing_loop      = NULL;
    typer->inside_declaration  = NULL;
    typer->array_literal_depth = 0;
    Type *ok = check_function_defn(typer, instance);
    DynamicArray stack = typer->enclosing_function_stack;
    typer_restore_state(typer, saved_state);
    typer->enclosing_function_stack = stack;
    typer->inside_declaration       = saved_state.inside_declaration;
    if (!ok) {
        report_error_ast(parser, LABEL_NOTE, (Ast *)given->identifier, "... in '%s' of %s, made for %s", given->identifier->name, type_to_str((Type *)iface), type_to_str(self_type));
        return NULL;
    }
    ident->type = instance->head.type;
    return instance;
}

// The method 'name' that the type gets from an interface it implements, or NULL
AstIdentifier *given_method(Typer *typer, TypeStruct *holder, Type *self_type, char *name) {
    DynamicArray *interfaces = implemented_interfaces(typer, holder, self_type);
    for (int i = 0; i < interfaces->count; i++) {
        TypeStruct *iface = ((TypeStruct **)interfaces->items)[i];
        AstStruct  *node  = iface->node->generic_struct ? iface->node->generic_struct : iface->node;
        for (int j = 0; j < node->inside_methods.count; j++) {
            AstDeclaration *decl = ((AstDeclaration **)node->inside_methods.items)[j];
            if (!is_given_method_declaration(decl)) continue;
            AstFunctionDefn *given = ((AstFunctionDefn **)decl->values.items)[0];
            if (strcmp(given->identifier->name, name) != 0) continue;
            AstFunctionDefn *instance = make_given_method(typer, given, iface, self_type, holder);
            return instance ? instance->identifier : NULL;
        }
    }
    return NULL;
}

//
// Types as values: a type where a value is wanted is its descriptor, a *Type, e.g 't := User;' or User.asStruct()
//

// *Type: the type of the member 'type' of the struct Any of the runtime
static Type *type_value_type(Typer *typer) {
    if (!typer->type_any || !typer->type_any->struct_defn) return NULL;
    AstIdentifier *member = get_struct_member(typer->type_any->struct_defn->node, "type");
    return member ? member->type : NULL;
}

static AstExpr *make_type_value(Typer *typer, Type *type, Ast *site) {
    AstTypeValue *value = ast_allocate(typer->parser, sizeof(AstTypeValue));
    value->head.head       = *site;
    value->head.head.kind  = AST_TYPE_VALUE;
    value->type      = type;
    value->head.type = type_value_type(typer);
    return (AstExpr *)value;
}

// The descriptor of a type of the runtime by its name, e.g TypeStruct, as a pointer to it. NULL if it isn't there
static Type *runtime_descriptor_pointer(Typer *typer, char *name) {
    AstIdentifier *ident = lookup_from_scope(typer->parser, typer->current_scope, name);
    if (!ident || !ident->type || ident->type->kind != TYPE_STRUCT || !is_prelude_identifier(typer, ident)) return NULL;
    return (Type *)generate_pointer_to_type(typer->parser, ident->type);
}

// The type of T.type: *TypeStruct of a struct, *TypeEnum of an enum, else *Type
static Type *type_member_type(Typer *typer, Type *named) {
    Type *specific = NULL;
    if (named->kind == TYPE_STRUCT) specific = runtime_descriptor_pointer(typer, "TypeStruct");
    if (named->kind == TYPE_ENUM)   specific = runtime_descriptor_pointer(typer, "TypeEnum");
    return specific ? specific : type_value_type(typer);
}

// The type that the left of a member access names, e.g User in User.type or int in int.type. NULL if it is a value
static Type *named_type_of_member_access(AstExpr *lhs, Type *type_lhs) {
    if (lhs->head.kind == AST_TYPE_VALUE) return ((AstTypeValue *)lhs)->is_name ? ((AstTypeValue *)lhs)->type : NULL;
    if (lhs->head.kind != AST_LITERAL || ((AstLiteral *)lhs)->kind != LITERAL_IDENTIFIER) return NULL;
    AstIdentifier *ident = ((AstLiteral *)lhs)->as.value.identifier.resolved_identifier;
    if (!ident || !(ident->flags & (IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_TYPE_ALIAS))) return NULL;
    return type_lhs;
}

static Type *check_type_value(Typer *typer, AstTypeValue *value) {
    Type *resolved = resolve_type(typer, value->type);
    if (!resolved) return NULL;
    value->type = resolved;
    Type *type = type_value_type(typer);
    if (!type) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)value, "Compiler Error: the type Type of the runtime isn't there");
        return NULL;
    }
    return type;
}

Type *check_member_access(Typer *typer, AstMemberAccess *ma) {
    if (ma->flags & MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN) return check_optional_chain(typer, (AstExpr *)ma, ma);
    bool code_member = false;   // c.text or c.type of a Code parameter c
    Type *code_member_type = check_code_member(typer, ma, &code_member);
    if (code_member) return code_member_type;
    bool as_type_base = typer->type_name_as_base;
    typer->type_name_as_base = false;

    // A qualified name e.g math.PI or m.Color
    bool failed = false;
    AstIdentifier *qualified = resolve_qualified_name(typer, (AstExpr *)ma, &failed);
    if (failed) return NULL;
    if (qualified) {
        AstLiteral *literal = make_resolved_identifier_literal(typer, qualified, (Ast *)ma);
        typer->type_name_as_base = as_type_base;
        Type *type = check_expression(typer, (AstExpr *)literal, NULL);
        if (!type) return NULL;
        ma->head.replacement = (AstExpr *)literal;
        return type;
    }

    typer->checking_place = typer->current_place; // e.g xs[i].x = 5 changes the element in the collection, so xs[i] is a place too
    typer->type_name_as_base = true;
    Type *type_lhs = check_expression(typer, ma->left, NULL);
    if (!type_lhs) return NULL;

    // T.type is the descriptor of T: a *TypeStruct of a struct, a *TypeEnum of an enum, else a *Type, e.g User.type.members
    {
        AstExpr *left = ma->left->replacement ? ma->left->replacement : ma->left;
        Type *named   = named_type_of_member_access(left, type_lhs);
        if (named && is_literal_identifier(ma->right) && strcmp(((AstLiteral *)ma->right)->as.value.identifier.name, "type") == 0) {
            AstTypeValue *value = (AstTypeValue *)make_type_value(typer, named, (Ast *)ma);
            value->head.type = type_member_type(typer, named);
            if (!value->head.type) return NULL;
            // For an editor: the 'type' is the descriptor struct, e.g TypeStruct, so hover and go to definition show it
            Type *descriptor = ((TypePointer *)value->head.type)->pointer_to;
            if (descriptor->kind == TYPE_STRUCT && ((TypeStruct *)descriptor)->node && ((TypeStruct *)descriptor)->node->identifier) {
                index_spelled_use((Ast *)ma->right, ((TypeStruct *)descriptor)->node->identifier, "type");
            }
            ma->head.replacement = (AstExpr *)value;
            return value->head.type;
        }
        AstFunctionDefn *type_static = named && named->kind != TYPE_STRUCT && is_literal_identifier(ma->right) ? find_type_static(typer, named, ((AstLiteral *)ma->right)->as.value.identifier.name) : NULL;
        if (type_static) {   // int.zero(): a @static function of an extend block of int
            AstLiteral *literal = make_resolved_identifier_literal(typer, type_static->identifier, (Ast *)ma);
            bool callee = typer->checking_callee;
            typer->checking_callee = true;   // It is only named here, so a generic one may be called too
            Type *type = check_expression(typer, (AstExpr *)literal, NULL);
            typer->checking_callee = callee;
            if (!type) return NULL;
            ma->head.replacement = (AstExpr *)literal;
            index_identifier_use((Ast *)ma->right, type_static->identifier);   // The literal is the whole int.zero
            return type;
        }
        if (named && left->head.kind == AST_TYPE_VALUE) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ma->right, "%s has no static member of that name", type_to_str(named));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Its descriptor is %s.type", type_to_str(named));
            return NULL;
        }
    }

    //
    // 1'st case : Member access on enum
    // @Cleanup - I think this bit of code can be better put elsewhere in a unary dot as that is what we are checking for here. e.g .ENUM
    //            That way, we wouldn't need to have an access kind for the member
    //
    AstExpr *lhs = ma->left->replacement ? ma->left->replacement : ma->left; // e.g m.Color in m.Color.Red
    if (type_lhs->kind == TYPE_ENUM && lhs->head.kind == AST_LITERAL && ((AstLiteral *)(lhs))->kind == LITERAL_IDENTIFIER) {
        char *ident_name    = ((AstLiteral *)(lhs))->as.value.identifier.name;
        TypeEnum *enum_defn = ((TypeEnum *)(type_lhs));
        AstIdentifier *lhs_ident = ((AstLiteral *)(lhs))->as.value.identifier.resolved_identifier;
        bool names_enum = strcmp(ident_name, enum_defn->identifier->name) == 0 || (lhs_ident && (lhs_ident->flags & IDENTIFIER_IS_TYPE_ALIAS)); // e.g Hue.Red with Hue :: Color;
        if (names_enum) {

            AstExpr *rhs = ma->right;
            if (rhs->head.kind == AST_LITERAL && ((AstLiteral *)(rhs))->kind == LITERAL_IDENTIFIER) {
                char *name = ((AstLiteral *)(rhs))->as.value.identifier.name;

                AstEnumerator *enum_member = find_enum_member(enum_defn->node, name);

                // A constant of every enum, of extend enum E, e.g Color.names
                AstFunctionDefn *enum_static = enum_member ? NULL : find_enum_static(typer, enum_defn, name);
                if (enum_static) return read_enum_static(typer, ma, enum_static, enum_defn);

                if (!enum_member) {
                    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(rhs), "%s is not a member of enum %s", name, enum_defn->identifier->name);
                    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(enum_defn), "Here is the definition of %s", enum_defn->identifier->name);
                    return NULL;
                }

                ma->access_kind = MEMBER_ACCESS_ENUM_MEMBER;
                ma->enum_member = enum_member;
                index_enumerator_use((Ast *)rhs, enum_member);

                return (Type *)(enum_defn);
            }
        }
    }

    bool is_static_member_access = false;
    if (type_lhs->kind == TYPE_STRUCT && lhs->head.kind == AST_LITERAL && ((AstLiteral *)(lhs))->kind == LITERAL_IDENTIFIER) {
        char *ident_name = ((AstLiteral *)(lhs))->as.value.identifier.name;
        AstIdentifier *ident = ((AstLiteral *)(lhs))->as.value.identifier.resolved_identifier;
        if (!ident) ident = lookup_from_scope(typer->parser, typer->current_scope, ident_name);
        assert(ident && "Typechecked the name of a struct, but didn't find it again while resolving member access");

        if (ident->flags & (IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_TYPE_ALIAS)) {
            is_static_member_access = true;
        }
    }

    // In an expression tree, a call that gives a value and an error is its value, e.g the *Author of p.author().name: the
    // tree is made into SQL, where it is a join, and isn't run
    if (type_lhs->kind == TYPE_TUPLE && ma->left->head.kind == AST_FUNCTION_CALL && typer->enclosing_function && typer->enclosing_function->is_code_lambda) {
        TypeTuple *tuple = (TypeTuple *)type_lhs;
        if (tuple->types.count > 0) {
            type_lhs = ((Type **)tuple->types.items)[0];
            ma->left->type = type_lhs; // Also for a method called on it, e.g c.post().author()
            mark_runs_only_as_tree(typer);
        }
    }

    //
    // 2'nd case : Member access on struct
    //
    TypeStruct *struct_type = NULL;
    bool valid_lhs = false;

    if (type_lhs->kind == TYPE_POINTER) {
        Type *points_to = ((TypePointer *)(type_lhs))->pointer_to;

        if (points_to->kind == TYPE_STRUCT) {
            struct_type = (TypeStruct *)(points_to);
            valid_lhs = true;
        }

        if (points_to->kind == TYPE_ARRAY) {
            TypeArray *array_defn = (TypeArray *)(points_to);

            struct_type = array_defn->struct_defn;
            valid_lhs = true;
        }

    }
    else if (type_lhs->kind == TYPE_STRUCT) {
        struct_type = (TypeStruct *)(type_lhs);
        valid_lhs = true;
    }
    else if (type_lhs->kind == TYPE_ARRAY) {
        TypeArray *array_defn = (TypeArray *)(type_lhs);
        struct_type = array_defn->struct_defn;
        valid_lhs = true;
    }
    else if (type_lhs->kind == TYPE_VARIADIC) {
        TypeVariadic *variadic = (TypeVariadic *)(type_lhs);
        struct_type = variadic->slice->struct_defn;
        valid_lhs = true;
    }
    else if (type_lhs->kind == TYPE_ANY) {
        TypeAny *any = (TypeAny *)(type_lhs);
        struct_type = any->struct_defn;
        valid_lhs = true;
    }
    else if (type_lhs->kind == TYPE_STRING) {
        TypeString *str = (TypeString *)(type_lhs);
        struct_type = str->struct_defn;
        valid_lhs = true;
    }

    // The methods of a newtype that isn't a struct, e.g m.toFeet() with 'toFeet :: method (m: Meters)'. A newtype of a string
    // has the members of a string, but not its methods
    Type *newtype_value = type_lhs->kind == TYPE_POINTER ? ((TypePointer *)type_lhs)->pointer_to : type_lhs;
    if (newtype_value->newtype && newtype_value->kind != TYPE_STRUCT && is_literal_identifier(ma->right)) {
        char *name = ((AstLiteral *)ma->right)->as.value.identifier.name;
        TypeStruct *holder = method_holder_of(typer, newtype_value);
        AstIdentifier *method = holder ? get_struct_method(holder->node, name) : NULL;
        if (method) {
            index_identifier_use((Ast *)ma->right, method);
            ma->struct_type   = holder;
            ma->access_kind   = MEMBER_ACCESS_STRUCT_MEMBER;
            ma->struct_member = method;
            return method->type;
        }
        if (struct_type && get_struct_method(struct_type->node, name)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ma->right), "%s has no method '%s'. It is a newtype of string, and has the members of a string but not its methods", type_to_str(newtype_value), name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Cast it to use the method of string, e.g (x as string).%s()", name);
            return NULL;
        }
    }

    // The methods of any, e.g value.toInt() with 'toInt :: method (value: any) -> i64, bool'. Its members data and type come
    // from the struct Any, and a method of the same name as one of them can't be declared
    Type *any_value = type_lhs->kind == TYPE_POINTER ? ((TypePointer *)type_lhs)->pointer_to : type_lhs;
    if (any_value->kind == TYPE_ANY && typer->any_method_holder && is_literal_identifier(ma->right)) {
        char *name = ((AstLiteral *)ma->right)->as.value.identifier.name;
        AstIdentifier *method = get_struct_method(typer->any_method_holder->node, name);
        if (method) {
            index_identifier_use((Ast *)ma->right, method);
            ma->struct_type   = typer->any_method_holder;
            ma->access_kind   = MEMBER_ACCESS_STRUCT_MEMBER;
            ma->struct_member = method;
            return method->type;
        }
    }

    if (!valid_lhs) {
        // Methods on primitive types and enums e.g x.hash() with 'hash :: method (x: int) -> u64'
        Type *value_type = type_lhs->kind == TYPE_POINTER ? ((TypePointer *)type_lhs)->pointer_to : type_lhs;
        TypeStruct *holder = method_holder_of(typer, value_type);
        if (holder && is_literal_identifier(ma->right)) {
            char *name = ((AstLiteral *)ma->right)->as.value.identifier.name;
            AstIdentifier *method = get_struct_method(holder->node, name);
            if (!method) method = given_method(typer, holder, value_type, name);
            // The methods of every enum flags, e.g options.has(.verbose), unless the enum has one of that name
            if (!method && value_type->kind == TYPE_ENUM && ((TypeEnum *)value_type)->node->is_flags && typer->flags_method_holder) {
                method = get_struct_method(typer->flags_method_holder->node, name);
                if (method) holder = typer->flags_method_holder;
            }
            if (method) {
                ma->struct_type   = holder;
                ma->access_kind   = MEMBER_ACCESS_STRUCT_MEMBER;
                ma->struct_member = method;
                return method->type;
            }

            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ma->right), "Type %s has no method '%s'", type_to_str(type_lhs), name);
            Type *newtype = value_type->newtype ? value_type : NULL;
            if (newtype && newtype->newtype_base && method_holder_of(typer, newtype->newtype_base) && get_struct_method(method_holder_of(typer, newtype->newtype_base)->node, name)) {
                char *base = type_to_str(newtype->newtype_base);
                report_error_ast(typer->parser, LABEL_HINT, NULL, "%s is a newtype of %s, and a newtype has methods of its own. Give it one that uses the one of %s, e.g %s :: method (x: %s) -> ... { return (x as %s).%s(); }",
                    type_to_str(newtype), base, base, name, type_to_str(newtype), base, name);
            }
            return NULL;
        }

        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ma->left), "Cannot access into expression of type %s", type_to_str(type_lhs));
        return NULL;
    }

    // e.g a string member of a struct whose members have an error, so its type isn't resolved. That is reported
    if (struct_type == NULL) {
        if (errors_reported()) return NULL;
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(ma->left), "Compiler Error: The type %s has no members to look up", type_to_str(type_lhs));
        return NULL;
    }

    ma->struct_type = struct_type;

    AstFunctionCall *func_call = NULL;
    AstIdentifier   *member = NULL;
    char            *member_name = NULL;
    AstExpr         *rhs = ma->right;

    // Get out the member
    if (rhs->head.kind == AST_LITERAL && ((AstLiteral *)(rhs))->kind == LITERAL_IDENTIFIER) {
        AstLiteral *ident = (AstLiteral *) rhs;
        member_name = ident->as.value.identifier.name;

        // Check if its a method. Instances of generic structs also have the methods of their generic struct
        AstIdentifier *method = get_struct_method(struct_type->node, member_name);
        if (!method && struct_type->node->generic_struct) {
            method = get_struct_method(struct_type->node->generic_struct, member_name);
        }
        if (!method && !struct_type->node->is_interface && !get_struct_member(struct_type->node, member_name)) {
            method = given_method(typer, struct_type, (Type *)struct_type, member_name);
        }
        // The methods of slices, e.g xs.sort(), on a slice, a fixed array or a [..]T that isn't a List
        if (!method && (type_lhs->kind == TYPE_ARRAY || type_lhs->kind == TYPE_VARIADIC) && !get_struct_member(struct_type->node, member_name)) {
            TypeStruct *holder = method_holder_of(typer, type_lhs);
            method = get_struct_method(holder->node, member_name);
            if (method) {
                index_identifier_use((Ast *)rhs, method);
                ma->struct_type   = holder;
                ma->access_kind   = MEMBER_ACCESS_STRUCT_MEMBER;
                ma->struct_member = method;
                return method->type;
            }
        }
        if (method) {
            member = method;

            // if (method->type->kind != TYPE_FUNCTION) {
            //     report_error_ast(typer->parser, LABEL_ERROR, (Ast *) rhs, "Member %s is not a callable function", method->name);
            //     return NULL;
            // }

            // AstFunctionDefn *func_defn = ((TypeFunction *)method->type)->node;
            // func_call->func_defn = func_defn;
            // func_call->is_method_call = true;
            // func_call->belongs_to_struct = struct_type->node;
    
            // // Rewrite the method call into a plain function call, with the 0'th
            // // argument being the left-hand side of the member access
            // // e.g
            // // `foo.bar(x)` -> `bar(foo, x)`
            // bool ok = rewrite_as_method_call(typer, func_call, ma);
            // if (!ok) return NULL;
    
            // Type *func_type = check_function_call(typer, func_call);
            // if (!func_type) return NULL;
    
            ma->access_kind = MEMBER_ACCESS_STRUCT_MEMBER;
        }
        else if (is_static_member_access && struct_type->node->is_union && union_variant(struct_type, member_name)) {
            // A variant without a value e.g Shape.empty
            AstIdentifier *variant = union_variant(struct_type, member_name);
            if (variant->type == NULL) return NULL; // The union has an error, which is reported
            if (variant->type->kind != TYPE_VOID) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)rhs, "The variant '%s' needs a value", member_name);
                report_error_ast(typer->parser, LABEL_HINT, NULL, "e.g %s{%s: ...}", type_to_str((Type *)struct_type), member_name);
                return NULL;
            }
            index_identifier_use((Ast *)rhs, variant);
            AstStructLiteral *literal = make_union_literal(typer, struct_type, variant, (Ast *)ma);
            Type *type = check_expression(typer, (AstExpr *)literal, (Type *)struct_type);
            if (!type) return NULL;
            ma->head.replacement = (AstExpr *)literal;
            return type;
        }
        else if (is_static_member_access) {
            if (struct_type->node->type_params.count > 0) {
                // A function of a generic struct that doesn't use its type parameters, e.g List.makeStatic<int>() with
                // 'makeStatic :: <U>(...) -> List<U>', is the same for every instance, so it is a function of the
                // generic struct itself
                AstIdentifier *constant = find_identifier_in_scope(struct_type->node->static_members, member_name);
                // A @static function of an extend block, e.g List.filled<int>(3, 0) of 'extend List<T>': one generic function
                if (constant && (constant->flags & IDENTIFIER_IS_EXTEND_STATIC)) {
                    if (!report_if_extend_static_not_seen(typer, constant, struct_type->node, (Ast *)rhs)) return NULL;
                    ma->access_kind   = MEMBER_ACCESS_STATIC_STRUCT_MEMBER;
                    ma->struct_member = constant;
                    index_identifier_use((Ast *)rhs, constant);
                    if (!check_declaration_of(typer, constant)) return NULL;
                    return constant->type;
                }
                bool is_function = constant && constant->decl && (constant->decl->head.flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN);
                char *used = is_function ? declaration_uses_type_param(constant->decl, struct_type->node->type_params) : NULL;
                if (is_function && used == NULL) {
                    ma->access_kind   = MEMBER_ACCESS_STATIC_STRUCT_MEMBER;
                    ma->struct_member = constant;
                    index_identifier_use((Ast *)rhs, constant);
                    if (!check_generic_struct_function(typer, struct_type->node, constant, (Ast *)ma)) return NULL;
                    return constant->type;
                }

                // e.g List.make(16). The constants are of the instances, which have the type arguments
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ma->left, "'%s' is generic, so its constants are of its instances", struct_type->head.name);
                if (used) {
                    report_error_ast(typer->parser, LABEL_NOTE, NULL, "'%s' uses the type parameter %s of %s, so it is a function of each instance", member_name, used, struct_type->head.name);
                }
                report_error_ast(typer->parser, LABEL_HINT, NULL, "Give it type arguments e.g %s<int>.%s", struct_type->head.name, member_name);
                return NULL;
            }
            member = find_identifier_in_scope(struct_type->node->static_members, member_name);
            // Of an instance, e.g List<int>.filled(3, 0): the @static function of 'extend List<T>', of the generic struct
            if (!member && struct_type->node->generic_struct) {
                AstIdentifier *shared = find_identifier_in_scope(struct_type->node->generic_struct->static_members, member_name);
                if (shared && (shared->flags & IDENTIFIER_IS_EXTEND_STATIC)) {
                    if (!report_if_extend_static_not_seen(typer, shared, struct_type->node->generic_struct, (Ast *)rhs)) return NULL;
                    if (!check_declaration_of(typer, shared)) return NULL;
                    member = shared;
                }
            }
            ma->access_kind = MEMBER_ACCESS_STATIC_STRUCT_MEMBER;
            // e.g Point.origin() of 'extend Point' in another file
            if (member && (member->flags & IDENTIFIER_IS_EXTEND_STATIC) && !struct_type->node->generic_struct &&
                !report_if_extend_static_not_seen(typer, member, struct_type->node, (Ast *)rhs)) return NULL;
            if (member && struct_type->node->generic_struct && !check_instance_constant(typer, struct_type->node, member, (Ast *)ma)) return NULL;
        } 
        else if (struct_type->node->is_union && strcmp(member_name, "kind") == 0) {
            // shape.kind is the tag: which variant the union holds. It changes with the variant, so it can't be set
            if (typer->current_place && !(ma->head.head.flags & AST_FLAG_COMPILER_GENERATED)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)rhs, "The kind of a union can't be set. It changes when the union is given another variant");
                report_error_ast(typer->parser, LABEL_HINT, NULL, "e.g shape = %s{...}", type_to_str((Type *)struct_type));
                return NULL;
            }
            member = ((AstIdentifier **)struct_type->node->members->identifiers.items)[0];
            ma->access_kind = MEMBER_ACCESS_STRUCT_MEMBER;
        }
        else {
            member = get_struct_member(struct_type->node, member_name);
            ma->access_kind = MEMBER_ACCESS_STRUCT_MEMBER;

            // A member whose type has an error, e.g 'color: Colr;'. That is reported, so its uses fail without errors
            if (member && (member->type == NULL || member->type->kind == TYPE_NAME) && errors_reported()) {
                index_identifier_use((Ast *)rhs, member);
                return NULL;
            }

            // The variants of a union are read with a switch, which knows which one the union holds
            if (member && struct_type->node->is_union && !(ma->head.head.flags & AST_FLAG_COMPILER_GENERATED)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)rhs, "The variant '%s' of a union is read with a switch", member_name);
                report_error_ast(typer->parser, LABEL_HINT, NULL, "e.g switch v in value { case .%s { ... v ... } }", member_name);
                return NULL;
            }
        }

        ma->struct_member = member;
        if (member) index_identifier_use((Ast *)rhs, member);
    } 
    // else if (rhs->head.kind == AST_FUNCTION_CALL) {
    //     func_call = (AstFunctionCall *) rhs;

    //     // Method or function member call
    //     member_name = func_call->identifer->name;

    //     // Check if its a normal member of the struct (member function)
    //     member = get_struct_member(struct_type->node, member_name);
        
    //     if (member) {
    //         // Function member call e.g `myStruct.foo()`

    //         // We mark the function call as a lambda, as the actuall function that will be called is unknown
    //         // at compile time
    //         func_call->is_lambda_call = true;
    //         func_call->is_member_call = true;
    //         func_call->belongs_to_struct = struct_type->node;

    //         Type *func_type = check_function_call(typer, func_call);
    //         if (!func_type) return NULL;

    //         ma->flags |= MEMBER_ACCESS_FLAGS_RHS_IS_FUNCTION_CALL;
    //         ma->access_kind = MEMBER_ACCESS_STRUCT_MEMBER;
    //         ma->struct_member = member;
    //         ma->function_call = func_call;
    //     } else {
    //         // Check if its a method call
    //         AstIdentifier *method = get_struct_method(struct_type->node, member_name);
    //         if (method) {
    //             member = method;
    //             XXX;
    //         } else {
    //             // Fallthrough to 'not a member'
    //         }
    //     }

    // } 
    else {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(rhs), "Invalid member expression");
        return NULL;
    }

    // A member or method of an embedded member (@embed), e.g app.users.all() for app.users.table.all()
    if (!member && !is_static_member_access && member_name) {
        AstIdentifier *path[EMBED_DEPTH_LIMIT];
        int depth = find_embedded_path(typer, struct_type, member_name, path, (Ast *)rhs);
        if (depth < 0) return NULL; // In more than one embedded member, which is reported
        if (depth > 0) {
            AstExpr *left = ma->left;
            for (int i = 0; i < depth; i++) left = make_member_access_of(typer, left, path[i]->name);
            ma->left = left;
            return check_member_access(typer, ma);
        }
    }

    if (!member) {

        if (is_static_member_access && is_poisoned_name(typer->parser, member_name)) return NULL; // Its declaration has an error, which is reported

        if (is_static_member_access) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(rhs), "'%s' is not a static member of '%s'", member_name, type_to_str((Type *)struct_type));
        } else {
            if (!is_poisoned_name(typer->parser, member_name)) report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(rhs), "'%s' is not a member of '%s'", member_name, type_to_str((Type *)struct_type));
            // t := User; t.make(): a *Type variable is only known when the program runs, so it is a descriptor and not the type
            Type *descriptor = type_value_type(typer);
            if (descriptor && descriptor->kind == TYPE_POINTER && ((TypePointer *)descriptor)->pointer_to == (Type *)struct_type) {
                report_error_ast(typer->parser, LABEL_HINT, NULL, "A *Type in a variable is only known when the program runs, so it has the members of Type, and not the static functions of the type it describes. To use the type itself, make it a constant, e.g 'T :: User;' and then T.%s", member_name);
                return NULL;
            }
            // A method on slices, which a struct gets through @implements, e.g set.sort()
            const char *owner = type_lhs->kind != TYPE_ARRAY ? interface_giving(typer, member_name) : NULL;
            if (owner) {
                AstStruct *declared = struct_type->node->generic_struct ? struct_type->node->generic_struct : struct_type->node;
                report_error_ast(typer->parser, LABEL_HINT, NULL, "%s is a method of %s, which %s doesn't implement. A collection gets it with @implements(%s<T>) before its declaration",
                                 member_name, owner, declared->identifier->name, owner);
            }
        }

        if (type_lhs->kind == TYPE_ARRAY) {
            TypeArray *array = (TypeArray *) type_lhs;
            if (array->array_kind == ARRAY_DYNAMIC) {
                report_error_ast(typer->parser, LABEL_NOTE, NULL, "Dynamic arrays have the members .data, .count and .capacity");
            } else {
                report_error_ast(typer->parser, LABEL_NOTE, NULL, "Slices and fixed size arrays have the members .data and .count");
            }
        }
        else if (is_optional_type((Type *)struct_type)) {
            report_error_ast(typer->parser, LABEL_HINT, NULL, "It may be empty. Use ?. for the members of its value, e.g x?.%s, or check hasValue() and use value()", member_name);
        }
        else {
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(struct_type), "Here is the definition of %s", type_to_str((Type *)struct_type));
        }

        return NULL;
    }

    //
    // Sizing
    //

    // Reserve 8 bytes for small structure returns to make it easier to do member access calculations on chained function calls
    // if (ma->left->head.kind == AST_FUNCTION_CALL) {
    //     AstFunctionCall *call = (AstFunctionCall *) ma->left;
    //     Type *return_type_0 = ((Type **)call->func_defn->return_types.items)[0];
    //     if (return_type_0->kind == TYPE_STRUCT && return_type_0->size <= 8) {
    //         reserve_temporary_storage(typer->enclosing_function, 8);
    //     }
    // }
    // if (ma->right->head.kind == AST_FUNCTION_CALL) {
    //     AstFunctionCall *call = (AstFunctionCall *) ma->right;
    //     Type *return_type_0 = ((Type **)call->func_defn->return_types.items)[0];
    //     if (return_type_0->kind == TYPE_STRUCT && return_type_0->size <= 8) {
    //         reserve_temporary_storage(typer->enclosing_function, 8);
    //     }
    // }

    if (func_call) {
        return func_call->head.type;
    }

    if (!member->type) {
        // A member of a struct with an error, which is reported
        if (errors_reported()) return NULL;
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)member, "Compiler Error: Member has no type in 'check_member_access()'");
        return NULL;
    }

    return member->type;
}

//
// Unions
//

// The variant of a union with the name, or NULL. The hidden tag is not a variant
AstIdentifier *union_variant(TypeStruct *union_type, char *name) {
    AstIdentifier *member = get_struct_member(union_type->node, name);
    if (member == NULL || member->member_index == 0) return NULL;
    return member;
}

// The value of the kind (the tag) of a union for a variant e.g .circle of enum { circle, rect, empty }
AstExpr *union_kind_value(Typer *typer, AstIdentifier *variant, Ast *at) {
    AstEnumLiteral *kind  = ast_allocate(typer->parser, sizeof(AstEnumLiteral));
    kind->head.head.kind  = AST_ENUM_LITERAL;
    kind->head.head.file  = at->file;
    kind->head.head.start = at->start;
    kind->head.head.end   = at->end;
    kind->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    kind->identifier      = make_identifier_from_string(typer->parser, variant->name, NULL);
    kind->explicit_type   = ((AstIdentifier **)variant->scope->identifiers.items)[0]->type; // The type of the tag
    return (AstExpr *)kind;
}

// The initializer of the hidden tag for a variant e.g $tag: .circle. The first variant is 0, so a zeroed union holds it
AstStructInitializer *union_tag_initializer(Typer *typer, AstIdentifier *variant, Ast *at) {
    AstExpr *tag = union_kind_value(typer, variant, at);

    AstStructInitializer *init = ast_allocate(typer->parser, sizeof(AstStructInitializer));
    init->head.kind  = AST_STRUCT_INITIALIZER;
    init->head.file  = at->file;
    init->head.start = at->start;
    init->head.end   = at->end;
    init->designator = make_identifier_from_string(typer->parser, "$tag", NULL);
    init->value      = (AstExpr *)tag;
    return init;
}

// A union literal gives one variant its value e.g Shape{circle: Circle{2}}. The tag of the variant is added to it
bool check_union_literal(Typer *typer, AstStructLiteral *literal, TypeStruct *union_type) {
    if (literal->initializers.count == 0) {
        return true; // The first variant, zeroed
    }

    AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[0];
    if (literal->initializers.count > 1 || init->designator == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "A union holds one variant, so its literal gives one variant a value");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "e.g %s{%s: ...}", type_to_str((Type *)union_type), ((AstIdentifier **)union_type->node->members->identifiers.items)[1]->name);
        return false;
    }

    AstIdentifier *variant = union_variant(union_type, init->designator->name);
    if (variant == NULL) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)init->designator, "'%s' is not a variant of %s", init->designator->name, type_to_str((Type *)union_type));
        return false;
    }
    if (variant->type->kind == TYPE_VOID) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)init, "The variant '%s' has no value", variant->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Write it as %s.%s", type_to_str((Type *)union_type), variant->name);
        return false;
    }

    AstStructInitializer *tag = union_tag_initializer(typer, variant, (Ast *)init);
    da_append(&literal->initializers, tag);
    return true;
}

// The value of a variant without a value e.g Shape.empty
AstStructLiteral *make_union_literal(Typer *typer, TypeStruct *union_type, AstIdentifier *variant, Ast *at) {
    AstStructLiteral *literal = ast_allocate(typer->parser, sizeof(AstStructLiteral));
    literal->head.head.kind  = AST_STRUCT_LITERAL;
    literal->head.head.file  = at->file;
    literal->head.head.start = at->start;
    literal->head.head.end   = at->end;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->explicit_type   = NULL; // union_type is given when it is checked, as an explicit struct type means it was checked already
    (void)union_type;
    literal->initializers    = da_init(1, sizeof(AstStructInitializer *));
    AstStructInitializer *tag = union_tag_initializer(typer, variant, at);
    da_append(&literal->initializers, tag);
    return literal;
}

// The name of a member of a struct literal without a type that isn't written: the name of the member or the variable its
// value is, e.g title for {p.title}, name for {p.author().name} and count for {count}. NULL for other values
static AstLiteral *implied_member_name(AstExpr *value) {
    if (value->head.kind == AST_MEMBER_ACCESS) value = ((AstMemberAccess *)value)->right;
    if (value->head.kind == AST_LITERAL && ((AstLiteral *)value)->kind == LITERAL_IDENTIFIER) return (AstLiteral *)value;
    return NULL;
}

// An untyped number, e.g a constant 'Flags :: 0x0100 | 1', given to a member of a number type, e.g an i16, becomes that
// type when it fits, like in a declaration. False after an error
static bool untyped_number_fits(Typer *typer, Type *member_type, AstExpr *value) {
    if (!value->type || !is_untyped_type(value->type) || value->type->kind != TYPE_INTEGER) return true;
    if (member_type->kind != TYPE_INTEGER && member_type->kind != TYPE_FLOAT) return true;
    if (!leads_to_integer_overflow(typer, member_type, value)) return false;
    value->type = member_type;
    return true;
}

// A struct literal without a type, where no type is wanted e.g {name: u.name, age: u.age}. Its type is the anonymous struct
// of the names and the types of the values: struct { name: string; age: int; }. A member without a name gets the name of
// the member it reads, e.g {p.title, p.body} is {title: p.title, body: p.body}
static Type *check_inferred_struct_literal(Typer *typer, AstStructLiteral *literal) {
    Parser *parser = typer->parser;

    for (int i = 0; i < literal->initializers.count; i++) {
        AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[i];
        if (init->designator) continue;
        AstLiteral *name = implied_member_name(init->value);
        AstIdentifier *designator = make_identifier_from_string(parser, name->as.value.identifier.name, NULL);
        designator->head.file  = name->head.head.file;
        designator->head.start = name->head.head.start;
        designator->head.end   = name->head.head.end;
        init->designator = designator;
    }

    AstStruct *node      = ast_allocate(parser, sizeof(AstStruct));
    node->head.kind      = AST_STRUCT;
    node->head.file      = literal->head.head.file;
    node->head.start     = literal->head.head.start;
    node->head.end       = literal->head.head.end;
    node->type_params    = da_init(1, sizeof(AstIdentifier *));
    node->instances      = da_init(1, sizeof(TypeStruct *));
    node->inside_methods = da_init(1, sizeof(AstDeclaration *));
    node->is_anonymous   = true;
    node->members        = make_empty_struct_scope(parser, node);
    node->members->head.kind  = AST_BLOCK;
    node->members->head.file  = node->head.file;
    node->members->statements = da_init(literal->initializers.count, sizeof(Ast *));
    node->members->parent     = typer->current_scope;
    node->static_members = make_empty_struct_scope(parser, node);
    node->methods        = make_empty_struct_scope(parser, node);

    for (int i = 0; i < literal->initializers.count; i++) {
        AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[i];
        Type *type = check_expression(typer, init->value, NULL);
        if (!type) return NULL;
        if (is_untyped_type(type)) type = solidify_untyped_expr(init->value, type); // Like x := 1

        bool fixed_array = type->kind == TYPE_ARRAY && ((TypeArray *)type)->array_kind == ARRAY_FIXED;
        if (is_null_type(type)) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)init->value, "The member '%s' is null, which doesn't say its type, so the type of the struct can't be inferred", init->designator->name);
            report_error_ast(parser, LABEL_HINT, NULL, "Give the struct a type e.g struct { %s: ?int; } {...}", init->designator->name);
            return NULL;
        }
        if (type->kind == TYPE_VOID || type->kind == TYPE_TUPLE || fixed_array) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)init->value, "The member '%s' can't be a %s, so the type of the struct can't be inferred", init->designator->name, text_bold(type_to_str(type)));
            report_error_ast(parser, LABEL_HINT, NULL, "Give the struct a type e.g struct { %s: ...; } {...}", init->designator->name);
            return NULL;
        }

        AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
        decl->head.kind  = AST_DECLARATION;
        decl->head.file  = init->head.file;
        decl->head.start = init->head.start;
        decl->head.end   = init->head.end;
        decl->idents     = da_init(1, sizeof(AstIdentifier *));
        decl->values     = da_init(1, sizeof(AstExpr *));
        decl->type       = type;
        decl->flags      = DECLARATION_TYPED_NO_EXPR | DECLARATION_IS_STRUCT_MEMBER;

        AstIdentifier *member = ast_allocate(parser, sizeof(AstIdentifier));
        *member = *init->designator;
        member->type = type;
        member->decl = decl;
        da_append(&decl->idents, member);
        if (add_declaration_to_scope(parser, node->members, decl) != NULL) {
            // Reported e.g {a: 1, a: 2}. Two members without names can read members of the same name
            report_error_ast(parser, LABEL_HINT, NULL, "Give one of them a name of its own e.g {authorName: p.author().name, p.name}");
            return NULL;
        }
        da_append(&node->members->statements, decl);
    }

    AstIdentifier *ident = ast_allocate(parser, sizeof(AstIdentifier));
    ident->head.kind  = AST_IDENTIFIER;
    ident->head.file  = node->head.file;
    ident->head.start = node->head.start;
    ident->head.end   = node->head.end;
    ident->name       = "struct {...}";
    ident->flags      = IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_CONSTANT;
    node->identifier  = ident;

    TypeStruct *type_struct      = ast_allocate(parser, sizeof(TypeStruct));
    type_struct->head.head.kind  = AST_TYPE;
    type_struct->head.head.file  = node->head.file;
    type_struct->head.head.start = node->head.start;
    type_struct->head.head.end   = node->head.end;
    type_struct->head.kind       = TYPE_STRUCT;
    type_struct->head.name       = ident->name;
    type_struct->identifier      = ident;
    type_struct->node            = node;
    ident->type = (Type *)type_struct;

    Type *resolved = resolve_type(typer, (Type *)type_struct);
    if (!resolved) return NULL;
    TypeStruct *struct_defn = (TypeStruct *)resolved;

    for (int i = 0; i < literal->initializers.count; i++) {
        AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[i];
        init->member = get_struct_member(struct_defn->node, init->designator->name);
        index_identifier_use((Ast *)init->designator, init->member);
    }
    qsort(literal->initializers.items, literal->initializers.count, sizeof(AstStructInitializer *), compare_struct_initializers);

    literal->explicit_type = resolved;
    literal->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    if (typer->enclosing_function) reserve_temporary_storage(typer->enclosing_function, struct_defn->head.size);
    return resolved;
}

// True for {a: x, b: y} and {p.title, p.body}: a struct literal without a type, where each member has a name, written or
// that of the member it reads
static bool is_inferable_struct_literal(AstStructLiteral *literal) {
    if (literal->explicit_type || literal->initializers.count == 0) return false;
    bool named = false;
    for (int i = 0; i < literal->initializers.count; i++) {
        AstStructInitializer *init = ((AstStructInitializer **)literal->initializers.items)[i];
        if (init->designator) { named = true; continue; }
        if (!implied_member_name(init->value)) return false;
        if (init->value->head.kind == AST_MEMBER_ACCESS) named = true;
    }
    return named; // {x, y} of only variables is a literal of a type that is wanted, e.g Point
}

// The struct literals whose type comes from where they are written, e.g the {...} of 'people: []Person = [{...}]'.
// 'saad complete' gives the fields of such a literal (complete.c)
typedef struct InferredLiteral {
    AstFile   *file;
    int        open;   // The offset of its '{'
    AstStruct *node;
} InferredLiteral;
DynamicArray inferred_literals; // of InferredLiteral
bool         keep_inferred_literals;

Type *check_struct_literal(Typer *typer, AstStructLiteral *literal, Type *ctx_type) {
    TypeStruct *struct_defn = NULL;
    if (literal->explicit_type == NULL && (ctx_type == NULL || ctx_type->kind == TYPE_ANY) && is_inferable_struct_literal(literal)) {
        return check_inferred_struct_literal(typer, literal);
    }
    if (literal->explicit_type) {
        // Explicit type is used
        Type *type = literal->explicit_type;

        // The struct literal of an anonymous struct e.g struct { name: string; age: int; } {"ada", 36}
        if (type->kind == TYPE_STRUCT && ((TypeStruct *)type)->node->is_anonymous && !(literal->head.head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
            Type *resolved = resolve_type(typer, type);
            if (!resolved) return NULL;

            literal->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
            literal->explicit_type    = resolved;
            type = NULL; // Check the initializers below
            struct_defn = (TypeStruct *)resolved;
        }
        else if (type->kind == TYPE_STRUCT) {
            // Explicit type have already been resolved @Note - Currently this only happens in check_array_literal where the first expression is typechecked, and then all the expressions are again typechecked against that first expression, so we might end here.
            return literal->explicit_type;
        }

        else if (type->kind == TYPE_NAME || type->kind == TYPE_GENERIC_INSTANCE) {
            Type *resolved = resolve_type(typer, type);
            if (!resolved) return NULL;

            if (resolved->kind != TYPE_STRUCT) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(type), "'%s' is not the name of a struct. Type of '%s' is '%s'", resolved->name, resolved->name, type_to_str(type));
                return NULL;
            }
            
            literal->explicit_type = resolved;
            struct_defn = (TypeStruct *)(resolved);
        } else {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Struct literal cannot conform to type '%s'", type_to_str(ctx_type));
            return NULL;
        }
    }
    else {
        // Type is inferred from the type on the declaration
        if (ctx_type == NULL) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Type of struct literal could not be infered from the context");
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Give it a type e.g Point{1, 2}, or name each member e.g {x: 1, y: 2} to make it an anonymous struct");
            return NULL;
        }

        if (ctx_type->kind == TYPE_NAME) {
            fprintf(stderr, "%s:%d: Internal Compiler Error: Struct or enum type was not specialized before infering the struct literal", __FILE__, __LINE__);
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(literal), "... while infering this struct literal of type '%s'", type_to_str(ctx_type));
            return NULL;
        }

        if (ctx_type->kind != TYPE_STRUCT) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Struct literal cannot conform to type '%s'", type_to_str(ctx_type));
            return NULL;
        }

        struct_defn = (TypeStruct *)(ctx_type);
        if (keep_inferred_literals) {
            if (inferred_literals.items == NULL) inferred_literals = da_init(16, sizeof(InferredLiteral));
            InferredLiteral inferred = { literal->head.head.file, literal->head.head.start.input_idx, struct_defn->node };
            da_append(&inferred_literals, inferred);
        }
    }

    if (struct_defn->node->is_union && !(literal->head.head.flags & AST_FLAG_COMPILER_GENERATED)) {
        if (!check_union_literal(typer, literal, struct_defn)) return NULL;
    }

    DynamicArray members = struct_defn->node->members->identifiers;
    int curr_member_index = 0;
    for (int i = 0; i < literal->initializers.count; i++) {
        AstStructInitializer *init = ((AstStructInitializer **)(literal->initializers.items))[i];

        if (init->designator != NULL) {
            AstIdentifier *member = get_struct_member(struct_defn->node, init->designator->name);
            if (member == NULL) {
                if (!is_poisoned_name(typer->parser, init->designator->name)) report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(init->designator), "'%s' is not a member of '%s'", init->designator->name, struct_defn->identifier->name);
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(struct_defn->node), "Here is the definition of '%s'", struct_defn->identifier->name);
                return NULL;
            }

            Type *member_type = member->type;
            Type *resolved  = check_expression(typer, init->value, member_type); // @Note - Passing down the member_type here, makes it possible for sub-struct initialization without explicitly having to type them
            if (!resolved) return NULL;

            if (member_type->kind == TYPE_ANY && init->value->type->kind != TYPE_ANY) {
                AstCast *any_cast = generate_cast_to_any(typer, init->value);
                if (!any_cast) return NULL;
                init->value = (AstExpr *) any_cast;
            }

            if (!untyped_number_fits(typer, member_type, init->value)) return NULL;
            if (!value_fits(member_type, init->value->type)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(init->value), "Type mismatch. Trying to assign member '%s' of type '%s' to value of type '%s'", member->name, type_to_str(member_type), type_to_str(init->value->type));
                hint_narrowing(typer, member_type, init->value->type);
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(struct_defn->node), "Here is the definition of '%s'", struct_defn->identifier->name);
                return NULL;
            }

            bool ok = leads_to_integer_overflow(typer, member_type, init->value);
            if (!ok) return NULL;

            init->member = member;
            index_identifier_use((Ast *)init->designator, member);
            curr_member_index = member->member_index + 1;
        } else {
            if (curr_member_index > members.count - 1) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(init), "Initializing to unknown member of '%s'", type_to_str((Type *)(struct_defn)));
                return NULL;
            }
            
            AstIdentifier *member = ((AstIdentifier **)(members.items))[i];
            Type *member_type = member->type;
            Type *resolved  = check_expression(typer, init->value, member_type);
            if (!resolved) return NULL;

            if (member_type->kind == TYPE_ANY && init->value->type->kind != TYPE_ANY) {
                AstCast *any_cast = generate_cast_to_any(typer, init->value);
                if (!any_cast) return NULL;
                init->value = (AstExpr *) any_cast;
            }

            if (!untyped_number_fits(typer, member_type, init->value)) return NULL;
            if (!value_fits(member_type, init->value->type)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(init->value), "Type mismatch. Trying to assign to member '%s' of type '%s' to value of type '%s'", member->name, type_to_str(member_type), type_to_str(init->value->type));
                hint_narrowing(typer, member_type, init->value->type);
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(member), "Here is the member '%s' in %s", member->name, struct_defn->identifier->name);
                return NULL;
            }

            bool ok = leads_to_integer_overflow(typer, member_type, init->value);
            if (!ok) return NULL;

            init->member = member;
            curr_member_index += 1;
        }
    }

    // Sort the initializers by the member index
    qsort(literal->initializers.items, literal->initializers.count, sizeof(AstStructInitializer *), compare_struct_initializers);

    // Reserve space for the struct literal
    if (typer->enclosing_function) {
        reserve_temporary_storage(typer->enclosing_function, struct_defn->head.size);
    }

    return (Type *) struct_defn;
}

Type *biggest_type(Type *lhs, Type *rhs) {
    if (lhs->size >= rhs->size) return lhs;
    else                        return rhs;
}

// a ?? b: the value of the optional a, or b when it is empty. b is only computed when a is empty
static Type *check_optional_default(Typer *typer, AstBinary *binary, Type *ctx_type) {
    Parser *parser = typer->parser;
    Type *left = check_expression(typer, binary->left, ctx_type ? optional_type_of(typer, ctx_type, (Ast *)binary) : NULL);
    if (!left) return NULL;
    if (!is_optional_type(left)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)binary->left, "The left side of ?? must be an optional, but it is a %s", text_bold(type_to_str(left)));
        report_error_ast(parser, LABEL_HINT, NULL, "?? gives the value of an optional e.g age ?? 0 for an age: ?int");
        return NULL;
    }

    Type *inner = optional_inner_type(left);
    Type *right = check_expression(typer, binary->right, inner);
    if (!right) return NULL;

    // a ?? b ?? c, where b is an optional too
    if (is_optional_type(right) && types_are_equal(left, right)) return left;

    if (!types_are_equal(inner, right)) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)binary->right, "The right side of ?? must be a %s like the value of the left side, but it is a %s",
            text_bold(type_to_str(inner)), text_bold(type_to_str(right)));
        return NULL;
    }
    return inner;
}

//
// eval expr: the expression runs while compiling, in the interpreter of the IR (ir_interp.c), and the literal of its value
// takes its place. See docs/compile_time.md
//

bool run_thunk_at_compile_time(Parser *parser, AstFunctionDefn *thunk, bool (*ensure_checked)(void *, AstFunctionDefn *), void *context, Type *type, uint8_t *out, void **value);

// A function that an eval calls is checked before it is lowered, also when its file is checked later
static bool ensure_checked_for_run(void *context, AstFunctionDefn *func) {
    Typer *typer = context;
    // The checked flag is set before the body is checked (for recursion); the symbol name is given after it
    if (func->symbol_name) return true;
    if (func->head.head.flags & AST_FLAG_HAS_ERRORS) return false;
    if (func->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) {
        bool in_flight = false;
        for (int i = 0; i < typer->enclosing_function_stack.count; i++) {
            if (((AstFunctionDefn **)typer->enclosing_function_stack.items)[i] == func) in_flight = true;
        }
        if (!in_flight) return false; // Its body had errors, reported there
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)func, "This function is used by an eval inside its own body, before its body is checked");
        return false;
    }
    Typer saved_state = *typer;
    bool ok;
    if (func->identifier && func->identifier->decl) {
        ok = check_declaration_of(typer, func->identifier);
    } else {
        ok = check_function_defn(typer, func) != NULL;
    }
    typer_restore_state(typer, saved_state);
    return ok && func->symbol_name;
}

Type *run_type_value(void);

// If the type is *Type, or a pointer to a descriptor that starts with a Type, e.g *TypeStruct
static bool is_descriptor_pointer(Typer *typer, Type *type) {
    Type *wanted = type_value_type(typer);
    if (!wanted || !type || type->kind != TYPE_POINTER) return false;
    Type *pointee = ((TypePointer *)type)->pointer_to;
    Type *base    = ((TypePointer *)wanted)->pointer_to;
    if (pointee == base) return true;
    return pointee->kind == TYPE_STRUCT && base->kind == TYPE_STRUCT && embedded_offset((TypeStruct *)pointee, (TypeStruct *)base, 0) == 0;
}

// #type(expr): expr runs while compiling and gives a *Type. The type it describes takes the place of #type(...)
static Type *resolve_type_from_value(Typer *typer, TypeFromValue *type) {
    if (type->of) {   // typeof(expr)
        Type *of = check_expression(typer, type->of, NULL);
        return of ? resolve_type(typer, typeof_operand_type(type->of, of)) : NULL;
    }
    if (type->resolved) return type->resolved;
    AstRun *run = type->run;
    if (run->head.head.flags & AST_FLAG_HAS_ERRORS) return NULL;

    Type *thunk_type = check_short_lambda(typer, run->thunk, NULL, 0, NULL);
    if (!thunk_type) { run->head.head.flags |= AST_FLAG_HAS_ERRORS; return NULL; }
    Type *given = run->thunk->return_types.count > 0 ? ((Type **)run->thunk->return_types.items)[0] : NULL;
    if (!is_descriptor_pointer(typer, given)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)type, "A type written with eval is a *Type, and this gives %s", given ? type_to_str(given) : "nothing");
        report_error_ast(typer->parser, LABEL_HINT, NULL, "A type name is its *Type, e.g eval pick() of pick :: () -> *Type, or eval typeInfo<[256]u8>()");
        run->head.head.flags |= AST_FLAG_HAS_ERRORS;
        return NULL;
    }

    uint8_t out[16] = {0};
    if (!run->thunk->symbol_name) run->thunk->symbol_name = "__type_thunk";
    if (!run_thunk_at_compile_time(typer->parser, run->thunk, ensure_checked_for_run, typer, given, out, NULL)) {
        run->head.head.flags |= AST_FLAG_HAS_ERRORS;
        return NULL;
    }
    Type *held = run_type_value();
    if (!held) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)type, "This eval gave a *Type that is null, or doesn't describe a type of the program");
        run->head.head.flags |= AST_FLAG_HAS_ERRORS;
        return NULL;
    }
    held = resolve_type(typer, held);
    type->resolved = held;
    return held;
}

// The value of an eval may be a number, a bool or a string, so far
static bool is_runnable_result(Type *type) {
    if (type->newtype) return false;
    return type->kind == TYPE_INTEGER || type->kind == TYPE_FLOAT || type->kind == TYPE_BOOL || type->kind == TYPE_STRING;
}

// The text of a string literal of the bytes, as the lowering decodes it: a backslash and a 0 are escaped
static char *string_literal_text(const char *bytes, int64_t count, int *length) {
    char *text = malloc(count * 2 + 1);
    int n = 0;
    for (int64_t i = 0; i < count; i++) {
        if (bytes[i] == '\\')      { text[n++] = '\\'; text[n++] = '\\'; }
        else if (bytes[i] == '\0') { text[n++] = '\\'; text[n++] = '0'; }
        else text[n++] = bytes[i];
    }
    text[n] = '\0';
    *length = n;
    return text;
}

//
// insertcode text: see AstInsert and docs/compile_time.md
//

int  add_generated_code(Parser *parser, AstFile *source, const char *source_path, const char *header, const char *code, const char *footer);
bool parse_inserted_code(Parser *parser, AstInsert *insert, int first_token, AstExpr **expression);

// The bytes of a string literal as the program has them: its escapes, e.g \n, are decoded
static char *decoded_string_literal(const char *data, int length) {
    char *out = malloc(length + 1);
    int n = 0;
    for (int i = 0; i < length; i++) {
        if (data[i] != '\\' || i + 1 == length) { out[n++] = data[i]; continue; }
        char c = data[++i];
        switch (c) {
        case 'n':  out[n++] = '\n'; break;
        case 't':  out[n++] = '\t'; break;
        case 'r':  out[n++] = '\r'; break;
        case '0':  out[n++] = '\0'; break;
        default:   out[n++] = c;    break;   // \\ \" \'
        }
    }
    out[n] = '\0';
    return out;
}

// A path as it is written in generated.sd: from the folder of the main file, where the compiler is, if it is in it
static const char *path_from_project(const char *path) {
    // The main file's path is as it was given, from where the compiler was started: it is in the folder of the main file
    bool absolute = path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
    if (!absolute && !check_file_exists((char *)path)) {
        const char *name = path;
        for (const char *c = path; *c; c++) if (*c == '/' || *c == '\\') name = c + 1;
        return name;
    }
    static char cwd[1024];
    if (!cwd[0] && !getcwd(cwd, sizeof(cwd))) return path;
    size_t length = strlen(cwd);
    if (strncmp(path, cwd, length) == 0 && (path[length] == '/' || path[length] == '\\')) return path + length + 1;
    return path;
}

// The code of an insertcode has an error, reported in build/generated.sd. The insertcode gets one too, so the file it is in shows
// it, e.g in an editor. The names its code declares are poisoned, so their uses aren't errors as well
static void insert_failed(Typer *typer, AstInsert *insert, int names_before) {
    AstFile *generated = typer->parser->generated_file;
    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)insert, "The code of this insertcode has an error, in %s", generated ? generated->absolute_path : "build/generated.sd");
    insert->head.head.flags |= AST_FLAG_HAS_ERRORS;
    if (!insert->scope) return;
    for (int i = names_before; i < insert->scope->identifiers.count; i++) {
        ((AstIdentifier **)insert->scope->identifiers.items)[i]->flags |= IDENTIFIER_IS_POISONED;
    }
}

int lex_last_generated_code(Parser *parser, int code_start, int code_end);

// Where "<prefix>path:line" is in text, the line ending there or going on with a space, from 'from' on. -1 if it isn't
static int find_insert_marker(const char *text, int from, const char *prefix, const char *path, int line) {
    char marker[1200];
    int length = snprintf(marker, sizeof(marker), "%s%s:%d", prefix, path, line);
    for (const char *at = strstr(text + from, marker); at; at = strstr(at + 1, marker)) {
        bool line_start = at == text || at[-1] == '\n';
        if (line_start && (at[length] == '\n' || at[length] == ' ' || at[length] == '\r')) return (int)(at - text);
    }
    return -1;
}

// For an editor, which doesn't run the text: the code of the insertcode is the one in build/generated.sd of the last build. Its
// piece is found by its header and footer. Without one, e.g before the first build, the insertcode is left out, with no error.
// Hover and go to definition on the insertcode show its piece
static bool take_insert_from_last_build(Typer *typer, AstInsert *insert) {
    Parser *parser = typer->parser;
    const char *text = parser->last_generated_text;
    AstFile *file = insert->head.head.file;
    const char *path = file && file->absolute_path ? path_from_project(file->absolute_path) : "?";
    int line = insert->head.head.start.line;

    int header = find_insert_marker(text, 0, "// Generated by insertcode at ", path, line);
    int footer = header < 0 ? -1 : find_insert_marker(text, header, "// End of insertcode at ", path, line);
    if (footer < 0) {
        insert->head.head.flags |= AST_FLAG_HAS_ERRORS;   // Silently: there is no code of it yet
        return false;
    }
    int code_start = header;
    while (text[code_start] && text[code_start] != '\n') code_start++;
    if (text[code_start]) code_start++;
    while (strncmp(text + code_start, "// from ", 8) == 0) {   // The eval it came from
        while (text[code_start] && text[code_start] != '\n') code_start++;
        if (text[code_start]) code_start++;
    }
    if (code_start > footer) code_start = footer;

    int first = lex_last_generated_code(parser, code_start, footer);
    if (first < 0) { insert->head.head.flags |= AST_FLAG_HAS_ERRORS; return false; }
    insert->first_token = first;
    insert->generated   = true;

    if (program_index.enabled && file && parser->generated_file) {
        int code_end = footer;
        while (code_end > code_start && (text[code_end - 1] == '\n' || text[code_end - 1] == '\r')) code_end--;
        index_insert_piece(file, insert->head.head.start, parser->generated_file, code_start, code_end);
    }
    return true;
}

// Runs the text of the insertcode and adds its code to build/generated.sd, under where it came from. Its tokens are parsed
// where the insertcode is, by check_insert(), or right away by run_inserts_early() at the top of a file
static bool generate_insert(Typer *typer, AstInsert *insert) {
    Parser *parser = typer->parser;
    if (insert->generated) return true;
    if (insert->head.head.flags & AST_FLAG_HAS_ERRORS) return false;
    if (parser->last_generated_text) return take_insert_from_last_build(typer, insert);

    // The text: a string known while compiling
    Type *text_type = check_expression(typer, insert->text, NULL);
    if (!text_type) { insert->head.head.flags |= AST_FLAG_HAS_ERRORS; return false; }
    AstExpr *text = insert->text;
    while (text->replacement) text = text->replacement;
    if (text->head.kind != AST_LITERAL || ((AstLiteral *)text)->kind != LITERAL_STRING) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)insert->text, "insertcode wants a string known while compiling, and this is %s", text_type->kind == TYPE_STRING ? "a string only known when the program runs" : type_to_str(text_type));
        report_error_ast(parser, LABEL_HINT, NULL, "Make the code with an eval, e.g insertcode eval jsonWriter(User), or write it, e.g insertcode \"x := 1;\"");
        insert->head.head.flags |= AST_FLAG_HAS_ERRORS;
        return false;
    }
    AstLiteral *literal = (AstLiteral *)text;
    char *code = decoded_string_literal(literal->as.value.string.data, literal->as.value.string.length);

    // Where it came from, above the code in build/generated.sd, and below it where it ends
    AstFile *file = insert->head.head.file;
    const char *path = file && file->absolute_path ? path_from_project(file->absolute_path) : "?";
    int line = insert->head.head.start.line;
    char header[1024];
    int n = snprintf(header, sizeof(header), "// Generated by insertcode at %s:%d", path, line);
    AstFunctionDefn *func = insert->function;
    if (func && func->identifier) {
        AstStruct *owner = func->receiver_struct ? func->receiver_struct->node : func->static_struct;
        if (owner && owner->identifier) n += snprintf(header + n, sizeof(header) - n, " in %s.%s", owner->identifier->name, func->identifier->name);
        else                            n += snprintf(header + n, sizeof(header) - n, " in %s", func->identifier->name);
    } else if (insert->is_top_level) {
        n += snprintf(header + n, sizeof(header) - n, " at the top of the file");
    }
    n += snprintf(header + n, sizeof(header) - n, "\n");
    if (insert->text->head.kind == AST_RUN && file && file->text) {
        Pos start = insert->text->head.start, end = insert->text->head.end;
        int length = end.input_idx - start.input_idx;
        if (length > 200) length = 200;
        const char *source = file->text + start.input_idx;
        int shown = 0;
        while (shown < length && source[shown] != '\n') shown++;
        n += snprintf(header + n, sizeof(header) - n, "// from %.*s at %s:%d\n", shown, source, path, start.line);
    }
    char footer[1100];
    snprintf(footer, sizeof(footer), "// End of insertcode at %s:%d\n", path, line);

    int first = add_generated_code(parser, file, path, header, code, footer);
    free(code);
    if (first < 0) {
        insert_failed(typer, insert, insert->scope ? insert->scope->identifiers.count : 0);
        return false;
    }
    insert->first_token = first;
    insert->generated   = true;
    return true;
}

// Parses the code of the insertcode where it is. False after an error, which is reported
static bool parse_insert_code(Typer *typer, AstInsert *insert, AstExpr **expression) {
    int diagnostics_before = diagnostics.count;
    insert->names_before = insert->scope ? insert->scope->identifiers.count : 0;
    bool parsed = parse_inserted_code(typer->parser, insert, insert->first_token, expression);
    bool syntax_error = false;   // One the parser went on after counts too
    for (int i = diagnostics_before; i < diagnostics.count; i++) if (diagnostics.items[i].label == LABEL_ERROR) syntax_error = true;
    if (!parsed || syntax_error) {
        insert_failed(typer, insert, insert->names_before);
        return false;
    }
    insert->inserted = true;
    return true;
}

static bool run_insert_now(Typer *typer, AstInsert *insert);

static Type *check_insert(Typer *typer, AstInsert *insert, Type *ctx_type) {
    if (insert->head.head.flags & AST_FLAG_HAS_ERRORS) return NULL;
    // At the top of a file, its declarations are statements of the file, see run_inserts_early()
    if (insert->is_top_level) {   // e.g of a file the early pass didn't have
        if (!insert->inserted && !run_insert_now(typer, insert)) return NULL;
        return primitive_type(PRIMITIVE_VOID);
    }
    if (insert->inserted) return insert->is_statement ? primitive_type(PRIMITIVE_VOID) : insert->head.replacement->type;

    bool code_param = false;   // insertcode c of a Code parameter c
    Type *code_type = insert_code_parameter(typer, insert, &code_param);
    if (code_param) return code_type;

    if (!generate_insert(typer, insert)) return NULL;
    AstExpr *expression = NULL;
    if (!parse_insert_code(typer, insert, &expression)) return NULL;

    // Checked like code written where the insertcode is
    if (insert->is_statement) {
        bool ok = true;
        for (int i = 0; i < insert->statements.count; i++) {
            if (!check_statement(typer, ((Ast **)insert->statements.items)[i])) ok = false;
        }
        if (!ok) {
            insert_failed(typer, insert, insert->names_before);
            return NULL;
        }
        return primitive_type(PRIMITIVE_VOID);
    }
    Type *type = check_expression(typer, expression, ctx_type);
    if (!type) {
        insert_failed(typer, insert, insert->names_before);
        return NULL;
    }
    insert->head.replacement = expression;
    return type;
}

// If the insertcode runs once for each instance of a generic, e.g insertcode eval writer(T), when the instance is made
static bool insert_is_in_generic(AstInsert *insert) {
    for (AstFunctionDefn *f = insert->function; f; f = f->parent_function) {
        if (f->type_params.count > 0) return true;
        if (f->receiver_struct && f->receiver_struct->node && f->receiver_struct->node->type_params.count > 0) return true;
        if (f->static_struct && f->static_struct->type_params.count > 0) return true;
    }
    return false;
}

static int compare_inserts(const void *a, const void *b) {
    AstInsert *x = *(AstInsert **)a, *y = *(AstInsert **)b;
    const char *px = x->head.head.file && x->head.head.file->absolute_path ? path_from_project(x->head.head.file->absolute_path) : "";
    const char *py = y->head.head.file && y->head.head.file->absolute_path ? path_from_project(y->head.head.file->absolute_path) : "";
    int by_file = strcmp(px, py);
    if (by_file != 0) return by_file;
    return x->head.head.start.line != y->head.head.start.line ? x->head.head.start.line - y->head.head.start.line : x->head.head.start.col - y->head.head.start.col;
}

// The names that the code of an insertcode at the top of the file declared, for the other files of its namespace, which
// took the names of the file before (import_namespace_siblings)
void add_namespace_sibling_names(Typer *typer, AstFile *file, int names_before) {
    if (file->ns == NULL) return;
    for (int i = 0; i < file->ns->files.count; i++) {
        AstFile *sibling = ((AstFile **)file->ns->files.items)[i];
        if (sibling == file || !sibling->scope_prepared) continue;
        for (int j = names_before; j < file->scope->identifiers.count; j++) {
            AstIdentifier *ident = ((AstIdentifier **)file->scope->identifiers.items)[j];
            if (!is_declared_by(ident, file) || find_identifier_in_scope(sibling->scope, ident->name)) continue;
            da_append(&sibling->scope->identifiers, ident);
        }
    }
    (void)typer;
}

// Runs the insertcode now: its code is added to generated.sd, and parsed right away at the top of a file
static bool run_insert_now(Typer *typer, AstInsert *insert) {
    AstFile *file = insert->head.head.file;
    bool ok = true;
    if (insert->running || insert->generated) return true;
    insert->running = true;
    Typer saved_state = *typer;

    // The prelude first, which the eval of the text may use. The program's own imports are checked when they are used, so
    // their insertcode's run in their own order
    if (file->check_state == 0) {
        typer->current_file          = file;
        typer->current_scope         = file->scope;
        typer->parser->current_file  = file;
        typer->parser->current_scope = file->scope;
        for (int i = 0; i < file->statements.count; i++) {
            Ast *stmt = ((Ast **)file->statements.items)[i];
            if (stmt->kind == AST_IMPORT && ((AstImport *)stmt)->is_prelude && !check_statement_and_recover(typer, stmt)) ok = false;
        }
    }

    typer->current_file          = file;
    typer->current_scope         = insert->scope ? insert->scope : file->scope;
    typer->enclosing_function    = insert->function;
    typer->parser->current_file  = file;
    typer->parser->current_scope = typer->current_scope;
    // In a function, only a text that can't use its locals is made early: a string, or an eval
    bool string_text = insert->text->head.kind == AST_LITERAL && ((AstLiteral *)insert->text)->kind == LITERAL_STRING;
    if (!insert->is_top_level && insert->text->head.kind != AST_RUN && !string_text) {
        insert->running = false;
        typer_restore_state(typer, saved_state);
        return ok;
    }
    int diagnostics_before = diagnostics.count;
    bool generated = generate_insert(typer, insert);
    if (!generated && !insert->is_top_level) {
        // In a function, the text may use what the function declares before it, e.g a local constant, which isn't
        // checked yet: it is made again when the function is checked, and its errors are reported then
        diagnostics.count = diagnostics_before;
        insert->head.head.flags &= ~AST_FLAG_HAS_ERRORS;
        insert->text->head.flags &= ~(AST_FLAG_HAS_ERRORS | AST_FLAG_IS_TYPE_CHECKED);
        if (insert->text->head.kind == AST_RUN && ((AstRun *)insert->text)->thunk) ((AstRun *)insert->text)->thunk->head.head.flags &= ~(AST_FLAG_HAS_ERRORS | AST_FLAG_IS_TYPE_CHECKED);
        insert->running = false;
        typer_restore_state(typer, saved_state);
        return ok;
    }
    if (generated && insert->is_top_level) {
        int names_before = file->scope->identifiers.count;
        int statements_before = file->statements.count;
        AstExpr *unused = NULL;
        if (parse_insert_code(typer, insert, &unused)) {
            // Statements of the file, checked with its others, and their methods are registered like those
            for (int s = 0; s < insert->statements.count; s++) {
                Ast *stmt = ((Ast **)insert->statements.items)[s];
                da_append(&file->statements, stmt);
            }
            AstFile view = *file;   // Only the new statements
            view.statements = da_init(insert->statements.count + 1, sizeof(Ast *));
            for (int s = statements_before; s < file->statements.count; s++) {
                Ast *stmt = ((Ast **)file->statements.items)[s];
                da_append(&view.statements, stmt);
            }
            if (file->methods_registered && !register_methods_early(typer, &view)) ok = false;   // Else with the rest of the file
            add_namespace_sibling_names(typer, file, names_before);
        } else {
            ok = false;
        }
    }
    if (!generated) ok = false;
    insert->running = false;
    typer_restore_state(typer, saved_state);
    return ok;
}

// Runs the insertcode's of the program before the rest is checked, by file and line, so build/generated.sd is in that
// order. The code at the top of a file is parsed right away: its declarations are the file's, as if written there, so the
// rest of the program sees them. One in a function is parsed when the function is checked; one in a generic, for each
// instance, when it is made. An insertcode can't use names that another insertcode declares at the top of a file
bool run_inserts_early(Typer *typer) {
    Parser *parser = typer->parser;
    DynamicArray *inserts = &parser->inserts;
    if (inserts->count == 0) { parser->inserts_early_done = true; return true; }
    AstInsert **sorted = malloc(sizeof(AstInsert *) * inserts->count);
    memcpy(sorted, inserts->items, sizeof(AstInsert *) * inserts->count);
    qsort(sorted, inserts->count, sizeof(AstInsert *), compare_inserts);

    bool ok = true;
    int count = inserts->count;
    for (int i = 0; i < count; i++) {
        AstInsert *insert = sorted[i];
        if (insert_is_in_generic(insert)) continue;
        AstFile *file = insert->head.head.file;
        if (file == NULL || !file->scope_prepared) continue;   // A file that isn't part of the program (yet)

        if (!run_insert_now(typer, insert)) ok = false;
    }
    free(sorted);
    parser->inserts_early_done = true;
    return ok;
}

AstFunctionDefn *new_function_defn(Parser *parser);

// A read of a type's descriptor, e.g Color.type.values.count or User.type.fields[0].name: the descriptor is data that the
// compiler made, so the read is known while compiling
static bool reads_type_descriptor(AstExpr *expr) {
    while (expr) {
        while (expr->replacement && expr->replacement != expr) expr = expr->replacement;
        if (expr->head.kind == AST_TYPE_VALUE) return true;
        if (expr->head.kind == AST_MEMBER_ACCESS) {
            AstMemberAccess *ma = (AstMemberAccess *)expr;
            if (ma->left->head.kind == AST_TYPE_VALUE || (ma->left->replacement && ma->left->replacement->head.kind == AST_TYPE_VALUE)) {
                // E.type is the descriptor; E.name of a type's static, e.g Color.red, isn't
                AstExpr *left = ma->left->replacement ? ma->left->replacement : ma->left;
                return !((AstTypeValue *)left)->is_name;
            }
            expr = ma->left;
        } else if (expr->head.kind == AST_ARRAY_ACCESS) {
            AstArrayAccess *access = (AstArrayAccess *)expr;
            if (!is_constant_value(access->index_expr) && access->index_expr->head.kind != AST_LITERAL) return false;
            expr = access->left;
        } else {
            return false;
        }
    }
    return false;
}

// Where a constant is wanted, e.g N :: Color.type.values.count; or [Color.type.values.count]int, a read of a type's
// descriptor runs while compiling, as if written eval Color.type.values.count. Also inside an expression, e.g * 2
static void fold_type_descriptor_reads(Typer *typer, AstExpr **ptr) {
    AstExpr *expr = *ptr;
    if (expr == NULL) return;
    if (expr->head.kind == AST_BINARY) {
        fold_type_descriptor_reads(typer, &((AstBinary *)expr)->left);
        fold_type_descriptor_reads(typer, &((AstBinary *)expr)->right);
        return;
    }
    if (expr->head.kind == AST_UNARY) { fold_type_descriptor_reads(typer, &((AstUnary *)expr)->expr); return; }
    if (expr->head.kind != AST_MEMBER_ACCESS && expr->head.kind != AST_ARRAY_ACCESS) return;
    if (expr->type == NULL || !is_runnable_result(expr->type) || !reads_type_descriptor(expr)) return;

    Parser *parser = typer->parser;
    AstFunctionDefn *thunk = new_function_defn(parser);
    thunk->is_short_lambda = true;
    thunk->type_params = da_init(1, sizeof(AstIdentifier *));
    thunk->instances   = da_init(1, sizeof(AstFunctionDefn *));
    thunk->default_parameter_index = -1;
    thunk->parent_function = typer->enclosing_function;
    da_append(&thunk->return_types, expr->type);
    AstBlock *body = ast_allocate(parser, sizeof(AstBlock));
    body->head.kind   = AST_BLOCK;
    body->head.file   = expr->head.file;
    body->head.start  = expr->head.start;
    body->head.end    = expr->head.end;
    body->kind        = BLOCK_IMPERATIVE;
    body->parent      = typer->current_scope;
    body->statements  = da_init(1, sizeof(Ast *));
    body->identifiers = da_init(1, sizeof(AstIdentifier *));
    AstReturn *ret = ast_allocate(parser, sizeof(AstReturn));
    ret->head.kind  = AST_RETURN;
    ret->head.file  = expr->head.file;
    ret->head.start = expr->head.start;
    ret->head.end   = expr->head.end;
    ret->values     = da_init(1, sizeof(AstExpr *));
    da_append(&ret->values, expr);
    ret->enclosing_function = thunk;
    da_append(&body->statements, ret);
    thunk->body = body;
    AstIdentifier *ident = make_identifier_from_string(parser, "eval", NULL);
    ident->flags |= IDENTIFIER_IS_NAME_OF_FUNCTION;
    thunk->identifier = ident;
    thunk->head.head.kind  = AST_FUNCTION_DEFN;
    thunk->head.head.file  = expr->head.file;
    thunk->head.head.start = expr->head.start;
    thunk->head.head.end   = expr->head.end;
    thunk->calling_convention = CALLING_CONV_SAAD;
    TypeFunction *func_type = type_alloc(&parser->type_table, sizeof(TypeFunction));
    func_type->head.head.kind = AST_TYPE;
    func_type->head.kind      = TYPE_FUNCTION;
    func_type->head.size      = 8;
    func_type->node           = thunk;
    ident->type = (Type *)func_type;

    AstRun *run = ast_allocate(parser, sizeof(AstRun));
    run->head.head       = expr->head;
    run->head.head.kind  = AST_RUN;
    run->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    run->thunk           = thunk;
    int diagnostics_before = diagnostics.count;
    if (!check_run(typer, run) || !run->head.replacement) { diagnostics.count = diagnostics_before; return; }   // Left as it is
    *ptr = run->head.replacement;
}

static Type *check_run(Typer *typer, AstRun *run) {
    if (run->head.replacement) return run->head.replacement->type;
    if (run->head.head.flags & AST_FLAG_HAS_ERRORS) return NULL;
    if (run->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) return run->head.type; // It ran

    Type *thunk_type = check_short_lambda(typer, run->thunk, NULL, 0, NULL);
    if (!thunk_type) return NULL;
    Type *type = run->thunk->return_types.count > 0 ? ((Type **)run->thunk->return_types.items)[0] : primitive_type(PRIMITIVE_VOID);
    if (is_untyped_type(type)) type = type->kind == TYPE_FLOAT ? primitive_type(PRIMITIVE_F64) : primitive_type(PRIMITIVE_INT);
    if (type->kind == TYPE_TUPLE) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)run, "eval gives several values, and it can give only one");
        run->head.head.flags |= AST_FLAG_HAS_ERRORS;
        return NULL;
    }
    return run_and_keep_value(typer, run, type);
}

// Runs the thunk of the eval, which gives a value of the type, and keeps the value: a literal in the replacement, or
// what it points to too in run->value
static Type *run_and_keep_value(Typer *typer, AstRun *run, Type *type) {
    // A number, a bool or a string is a literal; any other value is copied out with what it points to (run_bake)
    bool literal_value = is_runnable_result(type);
    uint8_t out[16] = {0};
    void *value = NULL;
    if (!run->thunk->symbol_name) run->thunk->symbol_name = "__run_thunk";
    if (!run_thunk_at_compile_time(typer->parser, run->thunk, ensure_checked_for_run, typer, type, out, literal_value ? NULL : &value)) {
        run->head.head.flags |= AST_FLAG_HAS_ERRORS;
        return NULL;
    }
    if (!literal_value) {
        run->value = value;
        run->head.type = type;
        run->head.head.flags |= AST_FLAG_IS_TYPE_CHECKED;
        return type;
    }

    AstLiteral *literal = ast_allocate(typer->parser, sizeof(AstLiteral));
    literal->head.head       = run->head.head;
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    if (type->kind == TYPE_INTEGER) {
        int64_t value = 0;
        bool is_signed = ((TypePrimitive *)type)->kind == PRIMITIVE_I8 || ((TypePrimitive *)type)->kind == PRIMITIVE_I16 ||
                         ((TypePrimitive *)type)->kind == PRIMITIVE_I32 || ((TypePrimitive *)type)->kind == PRIMITIVE_INT ||
                         ((TypePrimitive *)type)->kind == PRIMITIVE_I64;
        switch (type->size) {
        case 1: value = is_signed ? (int64_t)*(int8_t *)out  : (int64_t)*(uint8_t *)out;  break;
        case 2: value = is_signed ? (int64_t)*(int16_t *)out : (int64_t)*(uint16_t *)out; break;
        case 4: value = is_signed ? (int64_t)*(int32_t *)out : (int64_t)*(uint32_t *)out; break;
        default: memcpy(&value, out, 8); break;
        }
        literal->kind = LITERAL_INTEGER;
        literal->as.value.integer = value;
    } else if (type->kind == TYPE_FLOAT) {
        double value = type->size == 4 ? (double)*(float *)out : *(double *)out;
        literal->kind = LITERAL_FLOAT;
        literal->as.value.floating = value;
    } else if (type->kind == TYPE_BOOL) {
        literal->kind = LITERAL_BOOLEAN;
        literal->as.value.boolean = out[0] != 0;
    } else {
        char   *data  = NULL;
        int64_t count = 0;
        memcpy(&data, out, 8);
        memcpy(&count, out + 8, 8);
        int length = 0;
        literal->kind = LITERAL_STRING;
        literal->as.value.string.data   = string_literal_text(data, count, &length);
        literal->as.value.string.length = length;
    }
    literal->head.type = type;
    Type *checked = check_expression(typer, (AstExpr *)literal, type);
    if (!checked) return NULL;
    literal->head.type = type;
    run->head.replacement = (AstExpr *)literal;
    return type;
}

// The @static function of every enum of that name, of 'extend enum E { ... }', or NULL
static AstFunctionDefn *find_enum_static(Typer *typer, TypeEnum *enum_type, char *name) {
    (void)enum_type;
    DynamicArray *statics = &typer->parser->enum_statics;
    for (int i = 0; i < statics->count; i++) {
        AstFunctionDefn *func = ((AstFunctionDefn **)statics->items)[i];
        if (strcmp(func->identifier->name, name) == 0) return func;
    }
    return NULL;
}

// E.c of a constant c of every enum, of 'extend enum E { c :: ...; }': its expression runs while compiling, once for each
// enum, and E.c is its value, e.g Color.count, also as the size of an array: [Color.count]int
static Type *read_enum_static(Typer *typer, AstMemberAccess *ma, AstFunctionDefn *func, TypeEnum *enum_type) {
    Parser *parser = typer->parser;
    index_identifier_use((Ast *)ma->right, func->identifier);
    if (!func->is_enum_constant) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ma->right, "%s is a static function, so it is called, e.g %s.%s(%s)", func->identifier->name, type_to_str((Type *)enum_type), func->identifier->name, func->parameters.count > 0 ? "..." : "");
        return NULL;
    }
    DynamicArray type_args = da_init(1, sizeof(Type *));
    Type *arg = (Type *)enum_type;
    da_append(&type_args, arg);
    AstFunctionDefn *instance = instantiate_generic_function(typer, func, type_args, (Ast *)ma);
    if (instance == NULL) return NULL;

    // One run for each enum, kept with the instance
    if (instance->enum_static_value == NULL) {
        Type *type = instance->return_types.count > 0 ? ((Type **)instance->return_types.items)[0] : NULL;
        if (type == NULL || type->kind == TYPE_VOID) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)ma->right, "%s gives no value, so it can't be read like a constant", func->identifier->name);
            return NULL;
        }
        AstRun *run = ast_allocate(parser, sizeof(AstRun));
        run->head.head      = ma->head.head;
        run->head.head.kind = AST_RUN;
        run->thunk          = instance;
        if (!run_and_keep_value(typer, run, type)) return NULL;
        if (!run->head.type) run->head.type = type;
        instance->enum_static_value = run;
    }
    AstRun *run = instance->enum_static_value;
    ma->head.replacement = run->head.replacement ? run->head.replacement : (AstExpr *)run;
    return run->head.replacement ? run->head.replacement->type : run->head.type;
}

// A number written in the program, e.g 2, 2.5 or -4.0
static bool is_number_literal(AstExpr *expr) {
    if (expr->head.kind == AST_UNARY && ((AstUnary *)expr)->operator == OP_UNARY_MINUS) return is_number_literal(((AstUnary *)expr)->expr);
    if (expr->head.kind != AST_LITERAL) return false;
    LiteralKind kind = ((AstLiteral *)expr)->kind;
    return kind == LITERAL_INTEGER || kind == LITERAL_FLOAT;
}

//
// Operators of the program's own, e.g 'operator + :: (a: Vector2, b: Vector2) -> Vector2'. a + b of two Vector2 is a call of it,
// which is the replacement of the binary, so the backends see a call. An operator is found by the types of its operands, which
// must be its parameters, except a number written in the program, e.g the 2 of v * 2 for a parameter of a float. See docs/operators.md
//

const char *declarable_operator_name(int token);

// A struct, an enum or a newtype can have operators of its own
static bool may_have_operators(Type *type) {
    if (type == NULL) return false;
    if (type->newtype) return true;
    if (type->kind == TYPE_ENUM) return true;
    return type->kind == TYPE_STRUCT;
}

// The operands of an operator are its parameters exactly, e.g an f32 isn't an f64 and a Meters isn't an f64
static bool operand_type_is(Type *param, Type *arg) {
    return types_are_equal(param, arg) && types_are_identical(param, arg);
}

// How well a value of the type 'arg' goes to a parameter of an operator: 2 when it is the type, 1 for a number written in the
// program that becomes a number of the parameter, 0 when it doesn't go
static int operand_match(Type *param, Type *arg) {
    if (is_untyped_type(arg) && (arg->kind == TYPE_INTEGER || arg->kind == TYPE_FLOAT)) {
        if (param->kind == TYPE_FLOAT) return 1;
        if (param->kind == TYPE_INTEGER && arg->kind == TYPE_INTEGER) return 1;
        return 0;
    }
    return operand_type_is(param, arg) ? 2 : 0;
}

// The types of the parameters of the operator are known once its declaration is checked. False if it has errors
static bool operator_is_checked(Typer *typer, AstFunctionDefn *op) {
    if (op->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) return true;
    if (op->head.head.flags & AST_FLAG_HAS_ERRORS) return false;

    // Its file first, like a namespace that is used, so that the file and the other files of its namespace are ready, e.g the
    // raymath.sd of the functions that the operators of raylib.sd call
    AstFile *file = op->head.head.file;
    if (file && file->check_state == 0) {
        Typer saved_state = *typer;
        check_file(typer, file);
        typer_restore_state(typer, saved_state);
        typer->enclosing_function_stack = saved_state.enclosing_function_stack;
        if (op->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) return true;
        if (op->head.head.flags & AST_FLAG_HAS_ERRORS) return false;
    }
    if (!check_declaration_of(typer, op->identifier)) return false;
    return (op->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) != 0;
}

// The name of a type without its namespace and type arguments, e.g Vector2 of raylib.Vector2 and Box of Box<int>
static bool same_base_name(const char *a, const char *b) {
    const char *dot_a = strrchr(a, '.'), *dot_b = strrchr(b, '.');
    if (dot_a && !strchr(dot_a, '<')) a = dot_a + 1;
    if (dot_b && !strchr(dot_b, '<')) b = dot_b + 1;
    size_t length_a = strcspn(a, "<"), length_b = strcspn(b, "<");
    return length_a == length_b && strncmp(a, b, length_a) == 0;
}

// Before an operator is checked, whether it may fit the operands, by the names of the types of its parameters as they are
// written. An operator that can't fit isn't checked, e.g an operator == of raylib for an == of two structs of the prelude, which
// is checked before raylib is
static bool operator_may_fit(Typer *typer, AstFunctionDefn *op, Type **operands, int count) {
    if (op->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) return true;

    // The prelude is checked first, and uses no operator of a namespace, which would be checked inside of it
    Namespace *prelude = typer->parser->collections_ns;
    bool prelude_checked = true;
    for (int i = 0; prelude && i < prelude->files.count; i++) {
        if (((AstFile **)prelude->files.items)[i]->check_state != 2) prelude_checked = false;
    }
    if (!prelude_checked && op->head.head.file && op->head.head.file->ns) return false;
    for (int i = 0; i < count; i++) {
        Type *param = (((AstIdentifier **)op->parameters.items)[i])->type;
        if (param == NULL) return true;
        if (param->kind != TYPE_NAME) {
            if (may_have_operators(operands[i])) return false; // e.g an f32 isn't a Vector2
            continue;
        }
        if (!may_have_operators(operands[i])) continue; // e.g a number for a newtype of a number
        Type *operand = operands[i];
        const char *name = operand->newtype ? operand->newtype->name : operand->name;
        if (name && same_base_name(param->name, name)) continue;

        // Another name for the type, which can't be told without checking it
        AstFile *file = op->head.head.file;
        AstIdentifier *named = file && file->scope && !strchr(param->name, '.') ? find_identifier_in_scope(file->scope, param->name) : NULL;
        bool is_alias = named && (named->flags & IDENTIFIER_IS_TYPE_ALIAS) && !(named->decl && (named->decl->flags & DECLARATION_NEWTYPE));
        if (named == NULL || is_alias) continue;
        return false;
    }
    return true;
}

static bool operator_is_visible(Typer *typer, AstFunctionDefn *op) {
    if (!(op->identifier->flags & IDENTIFIER_IS_PRIVATE)) return true;
    AstFile *from = typer->current_file;
    AstFile *decl = op->identifier->head.file;
    return decl == from || (decl && from && decl->ns && decl->ns == from->ns);
}

// If the operand fits the parameter of a generic operator, binding its type parameters, e.g Vec<int> for Vec<T> binds T to
// int. The parameter's type is as it is written, as the generic operator isn't checked for a type. A null fits a ?T
static bool unify_operand(AstFunctionDefn *op, Type *param, Type *arg, Type **bound) {
    if (param == NULL || arg == NULL) return false;
    if (param->kind == TYPE_NAME) {
        int index = type_param_index(op->type_params, param->name);
        if (index >= 0) {
            if (is_untyped_type(arg)) return bound[index] != NULL;   // e.g the 36 of age == 36, once T is known from age
            if (bound[index]) return types_are_equal(bound[index], arg) && types_are_identical(bound[index], arg);
            bound[index] = arg;
            return true;
        }
        const char *name = arg->newtype ? arg->newtype->name : arg->name;
        return name && same_base_name(param->name, name);
    }
    if (param->kind == TYPE_GENERIC_INSTANCE) {
        TypeGenericInstance *instance = (TypeGenericInstance *)param;
        if (is_null_type(arg)) return is_standard_collection_name(instance->head.name, "Optional");
        if (arg->kind != TYPE_STRUCT) return false;
        AstStruct *node = ((TypeStruct *)arg)->node;
        if (node == NULL || node->generic_struct == NULL || !same_base_name(instance->head.name, node->generic_struct->identifier->name)) return false;
        if (node->type_args.count != instance->type_args.count) return false;
        for (int i = 0; i < instance->type_args.count; i++) {
            if (!unify_operand(op, ((Type **)instance->type_args.items)[i], ((Type **)node->type_args.items)[i], bound)) return false;
        }
        return true;
    }
    if (param->kind == TYPE_POINTER) {
        return arg->kind == TYPE_POINTER && unify_operand(op, ((TypePointer *)param)->pointer_to, ((TypePointer *)arg)->pointer_to, bound);
    }
    if (param->kind == TYPE_ARRAY) {
        if (arg->kind != TYPE_ARRAY || ((TypeArray *)arg)->array_kind != ((TypeArray *)param)->array_kind) return false;
        return unify_operand(op, ((TypeArray *)param)->elem_type, ((TypeArray *)arg)->elem_type, bound);
    }
    return operand_match(param, arg) != 0;
}

// How well a generic operator fits the operands, or 0: 3 for an operand of a parameter of an exact type, e.g null or int, 2
// for one of a parameter with a shape, e.g Vec<T> or ?T, and 1 for one of a bare type parameter T, which fits anything. An operator of the exact types scores 4 for each, so it wins.
// Every type parameter must be bound by an operand
static int generic_operator_score(AstFunctionDefn *op, Type **operands, int count) {
    Type *bound[16] = {0};
    if (op->type_params.count > 16) return 0;
    int score = 0;
    for (int j = 0; j < count; j++) {
        AstIdentifier *param = ((AstIdentifier **)op->parameters.items)[j];
        if (!unify_operand(op, param->type, operands[j], bound)) return 0;
        bool bare  = param->type->kind == TYPE_NAME && type_param_index(op->type_params, param->type->name) >= 0;
        bool exact = is_null_type(param->type) || is_primitive_type(param->type->kind) || param->type->kind == TYPE_STRING;
        score += bare ? 1 : exact ? 3 : 2;   // e.g null of (?T, null) fits better than ?T of (?T, ?T)
    }
    for (int i = 0; i < op->type_params.count; i++) if (bound[i] == NULL) return 0;

    // null is an empty ?T only next to an optional, e.g age == null. Else it is the null of a pointer or an interface,
    // e.g allocator == null, which is the language's
    bool has_null = false, has_optional = false;
    for (int j = 0; j < count; j++) {
        if (is_null_type(operands[j])) has_null = true;
        if (is_optional_type(operands[j])) has_optional = true;
    }
    if (has_null && !has_optional) return 0;
    return score;
}

// The operator for the operands, or NULL. 'other' is set to a second operator that fits as well, which makes it ambiguous
static AstFunctionDefn *find_operator(Typer *typer, int token, Type **operands, int count, AstFunctionDefn **other) {
    AstFunctionDefn *best = NULL;
    int best_score = 0;
    *other = NULL;
    for (int i = 0; i < typer->parser->operators.count; i++) {
        AstFunctionDefn *op = ((AstFunctionDefn **)typer->parser->operators.items)[i];
        if (op->operator_token != token || op->parameters.count != count) continue;
        if (!operator_is_visible(typer, op)) continue;
        if (op->type_params.count > 0) {
            // A generic operator, e.g operator + :: <T>(a: Vec<T>, b: Vec<T>), fits by the types as they are written. Its call
            // makes the instance, like the call of a generic function
            int score = generic_operator_score(op, operands, count);
            if (score == 0 || !operator_is_checked(typer, op)) continue;
            if (score > best_score) { best = op; best_score = score; *other = NULL; }
            else if (score == best_score) *other = op;
            continue;
        }
        if (!operator_may_fit(typer, op, operands, count) || !operator_is_checked(typer, op)) continue;

        int score = 0;
        for (int j = 0; j < count; j++) {
            AstIdentifier *param = ((AstIdentifier **)op->parameters.items)[j];
            int match = operand_match(param->type, operands[j]);
            if (match == 0) { score = 0; break; }
            score += match * 2;
        }
        if (score == 0) continue;
        if (score > best_score) {
            best = op;
            best_score = score;
            *other = NULL;
        } else if (score == best_score) {
            *other = op;
        }
    }
    return best;
}

// The text of the parameters of an operator, e.g (Vector2, float)
static char *operator_parameters_text(AstFunctionDefn *op) {
    StringBuilder sb = sb_init(32);
    sb_append(&sb, "(");
    for (int i = 0; i < op->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)op->parameters.items)[i];
        sb_append(&sb, "%s%s", i > 0 ? ", " : "", param->type ? type_to_str(param->type) : "?");
    }
    sb_append(&sb, ")");
    return sb_to_string(&sb);
}

static void report_ambiguous_operator(Typer *typer, Ast *at, AstFunctionDefn *a, AstFunctionDefn *b) {
    report_error_ast(typer->parser, LABEL_ERROR, at, "Two operators %s fit here, %s and %s", declarable_operator_name(a->operator_token),
        operator_parameters_text(a), operator_parameters_text(b));
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)a->identifier, "Here is %s %s", a->identifier->name, operator_parameters_text(a));
    report_error_ast(typer->parser, LABEL_NOTE, (Ast *)b->identifier, "Here is %s %s", b->identifier->name, operator_parameters_text(b));
    report_error_ast(typer->parser, LABEL_HINT, NULL, "A number written in the program fits a parameter of any number type. Give it a type, e.g 2 as f32");
}

// The type of an operand as a parameter, e.g f32 for the 2.5 of v * 2.5
static char *operand_type_text(Type *type) {
    if (is_untyped_type(type) && type->kind == TYPE_FLOAT)   return "f32";
    if (is_untyped_type(type) && type->kind == TYPE_INTEGER) return "int";
    return type_to_str(type);
}

// No operator of the program for the operands. Says which ones there are for their types, and how to declare one
static void report_missing_operator(Typer *typer, Ast *at, int token, Type **operands, int count) {
    const char *name = declarable_operator_name(token);
    if (count == 1) report_error_ast(typer->parser, LABEL_ERROR, at, "%s has no operator %s", text_bold(type_to_str(operands[0])), name);
    else            report_error_ast(typer->parser, LABEL_ERROR, at, "There is no operator %s for a %s and a %s", name, text_bold(type_to_str(operands[0])), text_bold(is_untyped_type(operands[1]) ? "number" : type_to_str(operands[1])));

    int listed = 0;
    for (int i = 0; i < typer->parser->operators.count && listed < 4; i++) {
        AstFunctionDefn *op = ((AstFunctionDefn **)typer->parser->operators.items)[i];
        if (op->operator_token != token || !(op->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) || !operator_is_visible(typer, op)) continue;
        bool related = false;
        for (int j = 0; j < op->parameters.count; j++) {
            Type *param = (((AstIdentifier **)op->parameters.items)[j])->type;
            for (int k = 0; k < count; k++) if (may_have_operators(operands[k]) && operand_type_is(param, operands[k])) related = true;
        }
        if (!related) continue;
        report_error_ast(typer->parser, LABEL_NOTE, (Ast *)op->identifier, "There is %s %s", op->identifier->name, operator_parameters_text(op));
        listed += 1;
    }

    char *a = operand_type_text(operands[0]);
    if (count == 1) report_error_ast(typer->parser, LABEL_HINT, NULL, "Declare it, e.g operator %s :: (v: %s) -> %s { ... }", name, a, a);
    else            report_error_ast(typer->parser, LABEL_HINT, NULL, "Declare it, e.g operator %s :: (a: %s, b: %s) -> %s { ... }", name, a, operand_type_text(operands[1]),
                                     token == '<' || token == '>' || token == TOKEN_LESS_EQUAL || token == TOKEN_GREATER_EQUAL || token == TOKEN_DOUBLE_EQUAL ? "bool" : a);
}

// Makes the call of the operator with the operands, which were checked already. 'negate' makes it !op(a, b), for a != b
static AstExpr *make_operator_call(Typer *typer, Ast *at, AstFunctionDefn *op, AstExpr **operands, int count, bool negate) {
    Parser *parser = typer->parser;
    AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
    call->head.head       = *at;
    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    call->expression      = (AstExpr *)make_resolved_identifier_literal(typer, op->identifier, at);
    call->arguments       = da_init(count, sizeof(AstArgument *));
    call->type_args       = da_init(1, sizeof(Type *));
    call->paren_start_token.start = at->start;
    call->paren_start_token.end   = at->start;
    for (int i = 0; i < count; i++) {
        // A number written in the program is checked again, as a number of the parameter
        if (operands[i]->type && !is_untyped_type(operands[i]->type)) operands[i]->head.flags |= AST_FLAG_OPERAND_CHECKED;
        AstArgument *argument = generate_argument_from_expr(typer, operands[i]);
        da_append(&call->arguments, argument);
    }
    if (!negate) return (AstExpr *)call;

    AstUnary *not        = ast_allocate(parser, sizeof(AstUnary));
    not->head.head       = *at;
    not->head.head.kind  = AST_UNARY;
    not->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    not->operator        = OP_NOT;
    not->expr            = (AstExpr *)call;
    return (AstExpr *)not;
}

// a op b, or -a, with an operator of the program: the call of the operator is the replacement of the expression. Returns its
// type, or NULL with 'handled' false when there is no such operator
static Type *check_operator_call(Typer *typer, AstExpr *expr, int token, AstExpr **operands, Type **types, int count, bool *handled) {
    *handled = false;
    bool any = false;
    for (int i = 0; i < count; i++) if (may_have_operators(types[i])) any = true;
    int lookup = token == TOKEN_NOT_EQUAL ? TOKEN_DOUBLE_EQUAL : token;
    if (!any || declarable_operator_name(lookup) == NULL) return NULL;

    AstFunctionDefn *other = NULL;
    AstFunctionDefn *op = find_operator(typer, lookup, types, count, &other);
    if (op == NULL) return NULL;
    *handled = true;
    if (other) {
        report_ambiguous_operator(typer, (Ast *)expr, op, other);
        return NULL;
    }

    // For an editor: the operator goes to its declaration, e.g the + between a and b
    if (count == 2) index_operator_use(expr->head.file, operands[0]->head.end, operands[1]->head.start, token == TOKEN_NOT_EQUAL ? "!=" : declarable_operator_name(token), op->identifier);
    else            index_operator_use(expr->head.file, expr->head.start, operands[0]->head.start, "-", op->identifier);

    AstExpr *call = make_operator_call(typer, (Ast *)expr, op, operands, count, token == TOKEN_NOT_EQUAL);
    Type *type = check_expression(typer, call, NULL);
    if (!type) return NULL;
    expr->replacement = call;
    return type;
}

// The operator of a compound assignment, e.g + of +=, or 0
static int compound_assignment_operator(AssignOp op) {
    switch (op) {
    case ASSIGN_PLUS_EQUAL:   return '+';
    case ASSIGN_MINUS_EQUAL:  return '-';
    case ASSIGN_TIMES_EQUAL:  return '*';
    case ASSIGN_DIVIDE_EQUAL: return '/';
    case ASSIGN_MODULO_EQUAL: return '%';
    default: return 0;
    }
}

// a += b with an operator + of the program is a = a + b, where a is evaluated once: the first operand of the call is the
// value at the place, which the backend sets when it lowers the assignment. False with 'handled' false when there is no operator
static bool check_operator_assignment(Typer *typer, AstAssignment *assign, Type *lhs_type, Type *expr_type, bool *handled) {
    *handled = false;
    int token = compound_assignment_operator(assign->op);
    if (token == 0) return false;

    Type *types[2] = {lhs_type, expr_type};
    if (!may_have_operators(lhs_type) && !may_have_operators(expr_type)) return false;
    AstFunctionDefn *other = NULL;
    AstFunctionDefn *op = find_operator(typer, token, types, 2, &other);
    if (op == NULL) return false;
    *handled = true;
    if (other) {
        report_ambiguous_operator(typer, (Ast *)assign, op, other);
        return false;
    }

    AstOptionalValue *current = ast_allocate(typer->parser, sizeof(AstOptionalValue));
    current->head.head        = assign->lhs->head;
    current->head.head.kind   = AST_OPTIONAL_VALUE;
    current->head.head.flags  = AST_FLAG_COMPILER_GENERATED | AST_FLAG_IS_TYPE_CHECKED;
    current->head.type        = lhs_type;
    current->head.replacement = NULL;

    char spelled[4];
    snprintf(spelled, sizeof(spelled), "%s=", declarable_operator_name(token));
    index_operator_use(assign->head.file, assign->lhs->head.end, assign->expr->head.start, spelled, op->identifier);

    AstExpr *operands[2] = {(AstExpr *)current, assign->expr};
    AstExpr *call = make_operator_call(typer, (Ast *)assign, op, operands, 2, false);
    Type *type = check_expression(typer, call, NULL);
    if (!type) return false;
    if (!types_are_equal(type, lhs_type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)assign, "%s %s gives a %s, which can't be assigned to a %s", op->identifier->name,
            operator_parameters_text(op), text_bold(type_to_str(type)), text_bold(type_to_str(lhs_type)));
        return false;
    }
    assign->operator_call  = call;
    assign->operator_place = current;
    return true;
}

// Checks what an operator declares, once its signature is checked: what it takes, gives, and that it is the only one for its operands
static bool check_operator_signature(Typer *typer, AstFunctionDefn *op) {
    Parser *parser = typer->parser;
    const char *name = declarable_operator_name(op->operator_token);
    int count = op->parameters.count;
    bool comparison = op->operator_token == '<' || op->operator_token == '>' || op->operator_token == TOKEN_LESS_EQUAL ||
                      op->operator_token == TOKEN_GREATER_EQUAL || op->operator_token == TOKEN_DOUBLE_EQUAL;

    if (count != 2 && !(count == 1 && op->operator_token == '-')) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)op->identifier, "%s takes two parameters, the left and the right operand, not %d", op->identifier->name, count);
        if (op->operator_token == '-') report_error_ast(parser, LABEL_HINT, NULL, "Or one, for -v: operator - :: (v: Vector2) -> Vector2");
        return false;
    }
    if (op->has_default_parameters || op->is_variadic) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)op->identifier, "The parameters of an operator can't have default values or be variadic");
        return false;
    }
    bool has_own_type = false;
    for (int i = 0; i < count; i++) {
        AstIdentifier *param = ((AstIdentifier **)op->parameters.items)[i];
        if (may_have_operators(param->type)) has_own_type = true;
    }
    if (!has_own_type) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)op->identifier, "%s %s doesn't take a struct, an enum or a newtype", op->identifier->name, operator_parameters_text(op));
        report_error_ast(parser, LABEL_NOTE, NULL, "The operators of numbers, strings and pointers are those of the language. An operator of its own is for a type of the program, e.g operator %s :: (a: Vector2, b: Vector2) -> Vector2", name);
        return false;
    }
    Type *result = op->return_types.count == 1 ? ((Type **)op->return_types.items)[0] : NULL;
    if (result == NULL || result->kind == TYPE_VOID) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)op->identifier, "%s must give a value, e.g operator %s :: (a: Vector2, b: Vector2) -> %s", op->identifier->name, name, comparison ? "bool" : "Vector2");
        return false;
    }
    if (comparison && result->kind != TYPE_BOOL) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)op->identifier, "%s compares, so it gives a bool, not a %s", op->identifier->name, type_to_str(result));
        return false;
    }

    // Only one operator for the same operands
    for (int i = 0; i < parser->operators.count; i++) {
        AstFunctionDefn *other = ((AstFunctionDefn **)parser->operators.items)[i];
        if (other == op || other->operator_token != op->operator_token || other->parameters.count != count) continue;
        if (!(other->head.head.flags & AST_FLAG_IS_TYPE_CHECKED)) continue; // It compares itself with this one when it is checked
        if (other->type_params.count > 0 || op->type_params.count > 0) continue; // A generic one fits less well, so the other wins
        bool same = true;
        for (int j = 0; j < count; j++) {
            Type *a = (((AstIdentifier **)op->parameters.items)[j])->type;
            Type *b = (((AstIdentifier **)other->parameters.items)[j])->type;
            if (!operand_type_is(a, b)) same = false;
        }
        if (same) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)op->identifier, "Redeclaration of %s %s", op->identifier->name, operator_parameters_text(op));
            report_error_ast(parser, LABEL_NOTE, (Ast *)other->identifier, "Here is the previous declaration");
            return false;
        }
    }
    return true;
}

// The symbol of an operator, e.g operator_add$Vector2$Vector2. The backend makes it unique if two end up the same
static char *operator_symbol_name(AstFunctionDefn *op) {
    const char *word = "op";
    switch (op->operator_token) {
    case '+': word = "add"; break;
    case '-': word = op->parameters.count == 1 ? "neg" : "sub"; break;
    case '*': word = "mul"; break;
    case '/': word = "div"; break;
    case '%': word = "mod"; break;
    case '<': word = "lt"; break;
    case '>': word = "gt"; break;
    case TOKEN_LESS_EQUAL:    word = "le"; break;
    case TOKEN_GREATER_EQUAL: word = "ge"; break;
    case TOKEN_DOUBLE_EQUAL:  word = "eq"; break;
    }
    StringBuilder sb = sb_init(32);
    sb_append(&sb, "operator_%s", word);
    for (int i = 0; i < op->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)op->parameters.items)[i];
        sb_append(&sb, "$");
        append_mangled_name(&sb, type_to_str(param->type));
    }
    return sb_to_string(&sb);
}


//
// Kind enums and narrowing (docs/kind_enums.md)
//
// A value of an enum can name its subtype, e.g 'struct: TypeStruct' of TypeKind: a struct whose kind is .struct is a
// TypeStruct, which embeds the struct of the kind first. A check of the kind of a local or a parameter narrows it:
//
//     if t.kind == .struct { t.members }       t is a *TypeStruct in the block
//
// The narrowings are kept in typer->narrowings while the code they are for is checked: the block of an if, the right
// side of && and ||, the cases of a switch. The value of the variable is the same pointer, so nothing is lowered for it
//

// The struct that a struct embeds first, at offset 0, or null
static TypeStruct *first_embedded_struct(TypeStruct *type) {
    if (!type->node || !type->node->members) return NULL;
    DynamicArray members = type->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        if (member->flags & (IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_STRUCT_METHOD)) continue;
        if (!(member->flags & IDENTIFIER_IS_EMBEDDED) || !member->type || member->type->kind != TYPE_STRUCT || member->member_offset != 0) return NULL;
        return (TypeStruct *)member->type;
    }
    return NULL;
}

static bool same_struct(TypeStruct *a, TypeStruct *b) {
    return a == b || strcmp(type_identity((Type *)a), type_identity((Type *)b)) == 0;
}

// outer is inner, or embeds it first, or embeds a struct that does, e.g BinaryExpr embeds Expr, which embeds Code
static bool embeds_first(TypeStruct *outer, TypeStruct *inner) {
    for (TypeStruct *t = outer; t; t = first_embedded_struct(t)) {
        if (same_struct(t, inner)) return true;
    }
    return false;
}

// The subtype of a value, resolved where its enum is declared, or null when it has none
static TypeStruct *enumerator_subtype(Typer *typer, AstEnumerator *etor) {
    if (!etor->subtype) return NULL;
    if (etor->subtype->kind != TYPE_STRUCT || ((TypeStruct *)etor->subtype)->node == NULL || !(((TypeStruct *)etor->subtype)->node->head.flags & AST_FLAG_IS_TYPE_CHECKED)) {
        Typer saved_state = *typer;
        AstEnum *declared_in = etor->parent;
        typer->current_file  = declared_in->head.file ? declared_in->head.file : typer->current_file;
        typer->current_scope = declared_in->scope ? declared_in->scope : typer->current_scope;
        Type *resolved = resolve_type(typer, etor->subtype);
        typer_restore_state(typer, saved_state);
        if (!resolved) return NULL;
        if (resolved->kind != TYPE_STRUCT) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)etor->subtype, "The subtype of '.%s' is a struct that embeds the struct of the kind, not %s", etor->name, type_to_str(resolved));
            return NULL;
        }
        etor->subtype = resolved;
    }
    return (TypeStruct *)etor->subtype;
}

// A value or a group is in a group when it is written in its braces, or in those of a group in it
static bool in_enum_group(AstEnumerator *etor, AstEnumerator *group) {
    for (AstEnumerator *g = etor->group; g; g = g->group) if (g == group) return true;
    return false;
}

// What x is when x.kind is the value (or in the group): its own subtype, or that of the nearest group it is in. Each
// subtype on the way must embed the one of the group around it first, or the base of the enum. Null when none
static TypeStruct *kind_subtype(Typer *typer, AstEnumerator *etor, TypeStruct *base_of_enum, Ast *check) {
    TypeStruct *result = NULL;
    for (AstEnumerator *e = etor; e; e = e->group) {
        if (!e->subtype) continue;
        TypeStruct *subtype = enumerator_subtype(typer, e);
        if (!subtype) return NULL;
        if (!result) result = subtype;
        AstEnumerator *outer = e->group;
        while (outer && !outer->subtype) outer = outer->group;
        TypeStruct *base = outer ? enumerator_subtype(typer, outer) : base_of_enum;
        if (!base) return outer ? NULL : result;
        if (!embeds_first(subtype, base)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)e->subtype, "%s must embed %s first to be the subtype of '.%s'", subtype->identifier ? subtype->identifier->name : type_to_str((Type *)subtype), base->identifier ? base->identifier->name : type_to_str((Type *)base), e->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Make its first member '@embed head: %s;'", base->identifier ? base->identifier->name : type_to_str((Type *)base));
            if (check) report_error_ast(typer->parser, LABEL_NOTE, check, "Here is the check of the kind");
            e->subtype = NULL;   // Reported once
            return NULL;
        }
    }
    return result;
}

// 'NodeKind :: enum: Node': the base is a struct with one member of the enum, its kind, and each subtype embeds the
// subtype of the group around it first, or the base. Checked once, where the file of the enum is checked or where a
// kind narrows first. False when it has no base or has errors
static bool check_kind_enum(Typer *typer, AstEnum *ast_enum) {
    if (!ast_enum->base) return false;
    if (ast_enum->base_checked) return ast_enum->kind_member != NULL;
    ast_enum->base_checked = true;
    Parser *parser = typer->parser;
    char *name = ast_enum->identifier ? ast_enum->identifier->name : "the enum";
    if (ast_enum->is_flags) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ast_enum->base, "An enumflags can't be the kind of a struct, as a value has more flags");
        return false;
    }

    Typer saved_state = *typer;
    typer->current_file  = ast_enum->head.file ? ast_enum->head.file : typer->current_file;
    typer->current_scope = ast_enum->scope ? ast_enum->scope : typer->current_scope;
    Type *resolved = resolve_type(typer, ast_enum->base);
    typer_restore_state(typer, saved_state);
    if (!resolved) return false;
    if (resolved->kind != TYPE_STRUCT || !((TypeStruct *)resolved)->node) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ast_enum->base, "'%s' is the kind of a struct, not of %s", name, type_to_str(resolved));
        return false;
    }
    TypeStruct *base = (TypeStruct *)resolved;
    AstStruct  *node = base->node;
    if (!(node->head.flags & AST_FLAG_IS_TYPE_CHECKED) && base->identifier && !check_declaration_of(typer, base->identifier)) return false;
    ast_enum->base = resolved;

    // The member of the base that has the enum is its kind
    AstIdentifier *kind = NULL;
    DynamicArray members = node->members ? node->members->identifiers : (DynamicArray){0};
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        if (member->flags & (IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_STRUCT_METHOD)) continue;
        if (!member->type || member->type->kind != TYPE_ENUM || ((TypeEnum *)member->type)->node != ast_enum) continue;
        if (kind) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)member, "%s has two members of type %s, and the one that is its kind isn't known", base->identifier->name, name);
            report_error_ast(parser, LABEL_NOTE, (Ast *)kind, "Here is the other one");
            return false;
        }
        kind = member;
    }
    if (!kind) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ast_enum->base, "%s has no member of type %s, which would be its kind", base->identifier->name, name);
        report_error_ast(parser, LABEL_HINT, NULL, "e.g %s :: struct { kind: %s; ... }", base->identifier->name, name);
        return false;
    }

    // The subtypes, of the values and of the groups
    bool ok = true;
    for (int i = 0; i < ast_enum->enumerators.count; i++) {
        AstEnumerator *etor = ((AstEnumerator **)ast_enum->enumerators.items)[i];
        if (etor->subtype && !kind_subtype(typer, etor, base, NULL)) ok = false;
    }
    for (int i = 0; i < ast_enum->groups.count; i++) {
        AstEnumerator *group = ((AstEnumerator **)ast_enum->groups.items)[i];
        if (group->subtype && !kind_subtype(typer, group, base, NULL)) ok = false;
    }
    if (!ok) return false;
    ast_enum->kind_member = kind;
    return true;
}

// Code that can be read twice without a difference: names and members of them, e.g x.kind
static bool is_plain_place(AstExpr *expr);

// e.kind of a member of an embedded struct is e.head.kind: the identifier e under the embedded members, or null
static AstExpr *kind_holder_variable(AstExpr *left) {
    while (left && left->head.kind == AST_MEMBER_ACCESS && !left->replacement) {
        AstMemberAccess *step = (AstMemberAccess *)left;
        if (step->access_kind != MEMBER_ACCESS_STRUCT_MEMBER || !step->struct_member || !(step->struct_member->flags & IDENTIFIER_IS_EMBEDDED)) return NULL;
        left = step->left;
    }
    return left && is_literal_identifier(left) ? left : NULL;
}

static bool is_plain_place(AstExpr *expr) {
    if (expr->replacement) return false;
    if (is_literal_identifier(expr)) return true;
    if (expr->head.kind == AST_MEMBER_ACCESS) return is_plain_place(((AstMemberAccess *)expr)->left);
    return false;
}

// x.kind == .v (or !=) of a local or a parameter x, whose kind enum gives .v a subtype. Gives x and the pointer to the
// subtype it is when the check is true
static bool kind_check(Typer *typer, AstExpr *expr, AstIdentifier **variable, Type **narrowed, AstEnumerator **by, bool *equal) {
    if (expr->head.kind != AST_BINARY) return false;
    AstBinary *binary = (AstBinary *)expr;
    if (binary->operator != TOKEN_DOUBLE_EQUAL && binary->operator != TOKEN_NOT_EQUAL) return false;
    AstExpr *value = binary->right, *kind = binary->left;
    if (value->head.kind != AST_ENUM_LITERAL) { value = binary->left; kind = binary->right; }
    if (value->head.kind != AST_ENUM_LITERAL || kind->head.kind != AST_MEMBER_ACCESS) return false;
    AstEnumerator *etor = ((AstEnumLiteral *)value)->enum_member;
    AstMemberAccess *ma = (AstMemberAccess *)kind;
    if (!ma->left) return false;
    // e.kind of a member of an embedded struct is e.head.kind, so the variable is under the embedded members
    AstExpr *base = kind_holder_variable(ma->left);
    if (!base) return false;
    AstIdentifier *x = ((AstLiteral *)base)->as.value.identifier.resolved_identifier;
    if (!x) x = lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)base)->as.value.identifier.name);
    if (!x || (x->flags & (IDENTIFIER_IS_GLOBAL | IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_STRUCT_MEMBER)) || !x->type) return false;

    AstIdentifier *member = NULL;
    AstEnum *ast_enum = NULL;
    if (x->type->kind == TYPE_CODE && base == ma->left && is_literal_identifier(ma->right) &&
        strcmp(((AstLiteral *)ma->right)->as.value.identifier.name, "kind") == 0) {
        // c.kind of a Code parameter c, which is known while compiling: the kind of an *ast.Code
        Type *kinds = typer->parser->ast_file ? ast_type(typer, "AstKind", (Ast *)expr) : NULL;
        if (!kinds || kinds->kind != TYPE_ENUM || !check_kind_enum(typer, ((TypeEnum *)kinds)->node)) return false;
        ast_enum = ((TypeEnum *)kinds)->node;
        member   = ast_enum->kind_member;
    } else {
        // e.kind of a member of an embedded struct is e.head.kind
        AstMemberAccess *access = ma;
        while (access->head.replacement && access->head.replacement->head.kind == AST_MEMBER_ACCESS) access = (AstMemberAccess *)access->head.replacement;
        if (access->head.replacement || access->access_kind != MEMBER_ACCESS_STRUCT_MEMBER) return false;
        member = access->struct_member;
        if (!member || !member->type || member->type->kind != TYPE_ENUM) return false;
        ast_enum = ((TypeEnum *)member->type)->node;
    }
    if (!ast_enum || !ast_enum->has_subtypes) return false;
    if (!etor && ((AstEnumLiteral *)value)->identifier) {   // Of a condition that is known while compiling, which isn't checked
        char *name = ((AstEnumLiteral *)value)->identifier->name;
        etor = find_enum_member(ast_enum, name);
        if (!etor) etor = find_enum_group(ast_enum, name);
    }
    if (!etor || etor->parent != ast_enum) return false;
    Type *x_type = x->type;
    if (x_type->kind == TYPE_CODE) {   // A Code parameter, which is an *ast.Code as a value, or e.g an *ast.Expr
        x_type = typer->parser->ast_file ? code_value_type(typer, x_type, (Ast *)expr) : NULL;
        if (!x_type) return false;
    }
    if (x_type->kind != TYPE_POINTER) return false;
    Type *pointee = ((TypePointer *)x_type)->pointer_to;
    if (pointee->kind != TYPE_STRUCT) return false;
    TypeStruct *x_struct = (TypeStruct *)pointee;
    for (int i = typer->narrowings.count - 1; i >= 0; i--) {   // x may be narrowed already, e.g to an *Expr
        Narrowing *n = &((Narrowing *)typer->narrowings.items)[i];
        if (n->variable != x) continue;
        if (!n->ended) x_struct = (TypeStruct *)((TypePointer *)n->type)->pointer_to;
        break;
    }

    // Only the kind of the base narrows, e.g the kind of Node for 'NodeKind :: enum: Node'. Another struct may hold a
    // NodeKind too, which is just a value
    if (!check_kind_enum(typer, ast_enum) || member != ast_enum->kind_member) return false;
    TypeStruct *subtype = kind_subtype(typer, etor, (TypeStruct *)ast_enum->base, (Ast *)expr);
    if (!subtype) return false;
    if (!embeds_first(subtype, x_struct) || same_struct(subtype, x_struct)) return false;   // e.g a .return of an *Expr, which is never true

    *variable = x;
    *narrowed = pointer_to(typer, (Type *)subtype);
    *by       = etor;
    *equal    = binary->operator == TOKEN_DOUBLE_EQUAL;
    return true;
}

static void push_narrowing(Typer *typer, AstIdentifier *variable, Type *type, AstEnumerator *by, Ast *site) {
    if (!typer->narrowings.items) typer->narrowings = da_init(8, sizeof(Narrowing));
    Narrowing n = { .variable = variable, .type = type, .by = by, .site = site, .loop = typer->enclosing_loop };
    da_append(&typer->narrowings, n);
}

// The narrowings of a condition that was checked, where it is true (or false)
static void push_narrowings(Typer *typer, AstExpr *condition, bool when_true) {
    if (!condition) return;
    if (condition->head.kind == AST_UNARY && ((AstUnary *)condition)->operator == OP_NOT) {
        push_narrowings(typer, ((AstUnary *)condition)->expr, !when_true);
        return;
    }
    if (condition->head.kind == AST_BINARY) {
        AstBinary *binary = (AstBinary *)condition;
        if ((binary->operator == TOKEN_LOGICAL_AND && when_true) || (binary->operator == TOKEN_LOGICAL_OR && !when_true)) {
            push_narrowings(typer, binary->left, when_true);
            push_narrowings(typer, binary->right, when_true);
            return;
        }
    }
    AstIdentifier *variable; Type *type; AstEnumerator *by; bool equal;
    if (kind_check(typer, condition, &variable, &type, &by, &equal) && equal == when_true) push_narrowing(typer, variable, type, by, (Ast *)condition);
}

static void pop_narrowings(Typer *typer, int count) {
    if (typer->narrowings.count > count) typer->narrowings.count = count;
}

// The type of a variable where the code is now: what a check of its kind narrowed it to, or null
static Type *narrowed_type(Typer *typer, AstIdentifier *variable) {
    for (int i = typer->narrowings.count - 1; i >= 0; i--) {
        Narrowing *n = &((Narrowing *)typer->narrowings.items)[i];
        if (n->variable != variable) continue;
        return n->ended ? NULL : n->type;
    }
    return NULL;
}

// x = value ends the narrowings of x. In a loop inside the narrowing, the code before it would have the wrong type in the next round
static bool end_narrowings(Typer *typer, AstIdentifier *variable, Ast *at) {
    for (int i = typer->narrowings.count - 1; i >= 0; i--) {
        Narrowing *n = &((Narrowing *)typer->narrowings.items)[i];
        if (n->variable != variable || n->ended) continue;
        if (typer->enclosing_loop != n->loop) {
            report_error_ast(typer->parser, LABEL_ERROR, at, "'%s' is given another value in a loop where its kind narrows it to %s", variable->name, type_to_str(n->type));
            report_error_ast(typer->parser, LABEL_NOTE, n->site, "Here is the check of its kind");
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Give the value to another variable");
            return false;
        }
        n->ended = true;
    }
    return true;
}

// x.kind == .expr of a group: the kind is one of the values in its braces
static AstExpr *group_comparison(Typer *typer, AstBinary *binary, AstExpr *kind, AstEnumerator *group) {
    Ast *at = (Ast *)binary;
    if (!is_plain_place(kind)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)kind, "A group of values is compared to a variable or a member of one, e.g x.kind == .%s", group->name);
        report_error_ast(typer->parser, LABEL_HINT, NULL, "Give the kind to a variable first");
        return NULL;
    }
    // A range when no other value is between its values, e.g kind >= 0 && kind <= 3, else a compare for each of them
    AstEnum *ast_enum = group->parent;
    int64_t min = INT64_MAX, max = INT64_MIN;
    for (int i = 0; i < ast_enum->enumerators.count; i++) {
        AstEnumerator *etor = ((AstEnumerator **)ast_enum->enumerators.items)[i];
        if (!in_enum_group(etor, group)) continue;
        if (etor->value < min) min = etor->value;
        if (etor->value > max) max = etor->value;
    }
    bool range = true;
    for (int i = 0; range && i < ast_enum->enumerators.count; i++) {
        AstEnumerator *etor = ((AstEnumerator **)ast_enum->enumerators.items)[i];
        if (!in_enum_group(etor, group) && etor->value >= min && etor->value <= max) range = false;
    }
    AstExpr *in = NULL;
    if (range && min == max) {
        in = (AstExpr *)make_binary(typer, TOKEN_DOUBLE_EQUAL, kind, tree_integer(typer, min, at), at);
    } else if (range) {
        AstExpr *first = (AstExpr *)make_binary(typer, TOKEN_GREATER_EQUAL, kind, tree_integer(typer, min, at), at);
        AstExpr *last  = (AstExpr *)make_binary(typer, TOKEN_LESS_EQUAL, kind, tree_integer(typer, max, at), at);
        in = (AstExpr *)make_binary(typer, TOKEN_LOGICAL_AND, first, last, at);
    } else {
        for (int i = 0; i < ast_enum->enumerators.count; i++) {
            AstEnumerator *etor = ((AstEnumerator **)ast_enum->enumerators.items)[i];
            if (!in_enum_group(etor, group)) continue;
            AstExpr *is = (AstExpr *)make_binary(typer, TOKEN_DOUBLE_EQUAL, kind, tree_integer(typer, etor->value, at), at);
            in = in ? (AstExpr *)make_binary(typer, TOKEN_LOGICAL_OR, in, is, at) : is;
        }
    }
    if (binary->operator == TOKEN_NOT_EQUAL) {
        AstUnary *not = ast_allocate(typer->parser, sizeof(AstUnary));
        not->head.head      = in->head;
        not->head.head.kind = AST_UNARY;
        not->operator       = OP_NOT;
        not->expr           = in;
        in = (AstExpr *)not;
    }
    return in;
}

Type *check_binary(Typer *typer, AstBinary *binary, Type *ctx_type) {

    Type *ti_lhs = NULL;
    Type *ti_rhs = NULL;

    if ((int)binary->operator == OP_OPTIONAL_DEFAULT) return check_optional_default(typer, binary, ctx_type);

    bool checked_both_sides = false;

    // The sides of a comparison don't take the type wanted of it, which is a bool, e.g of ok: bool = p == {1, 2}
    Type *side_ctx = is_comparison_operator(binary->operator) ? NULL : ctx_type;

    // a && b: b is checked where a is true, so a check of a kind in a narrows in b, e.g t.kind == .struct && t.members.count > 0
    if (binary->operator == TOKEN_LOGICAL_AND || binary->operator == TOKEN_LOGICAL_OR) {
        ti_lhs = check_expression(typer, binary->left, side_ctx);
        if (!ti_lhs) return NULL;
        int narrowed = typer->narrowings.count;
        push_narrowings(typer, binary->left, binary->operator == TOKEN_LOGICAL_AND);
        ti_rhs = check_expression(typer, binary->right, side_ctx);
        pop_narrowings(typer, narrowed);
        if (!ti_rhs) return NULL;
        checked_both_sides = true;
    }

    // x == default and x != default: the other side gives default its type
    bool left_default  = binary->left->head.kind == AST_DEFAULT_VALUE;
    bool right_default = binary->right->head.kind == AST_DEFAULT_VALUE;
    if (!checked_both_sides && (left_default != right_default) && (binary->operator == TOKEN_DOUBLE_EQUAL || binary->operator == TOKEN_NOT_EQUAL)) {
        AstExpr *other = left_default ? binary->right : binary->left;
        Type *other_type = check_expression(typer, other, NULL);
        if (!other_type) return NULL;
        if (is_untyped_type(other_type)) other_type = solidify_untyped_expr(other, other_type);
        Type *default_type = check_expression(typer, left_default ? binary->left : binary->right, other_type);
        if (!default_type) return NULL;
        ti_lhs = left_default ? default_type : other_type;
        ti_rhs = left_default ? other_type : default_type;
        checked_both_sides = true;
    }

    // p == {1, 2}: a struct literal without its type takes the type of the other side
    bool left_struct  = binary->left->head.kind == AST_STRUCT_LITERAL && ((AstStructLiteral *)binary->left)->explicit_type == NULL;
    bool right_struct = binary->right->head.kind == AST_STRUCT_LITERAL && ((AstStructLiteral *)binary->right)->explicit_type == NULL;
    if (!checked_both_sides && left_struct != right_struct && is_comparison_operator(binary->operator)) {
        AstExpr *other = left_struct ? binary->right : binary->left;
        Type *other_type = check_expression(typer, other, NULL);
        if (!other_type) return NULL;
        Type *literal_type = check_expression(typer, left_struct ? binary->left : binary->right, other_type);
        if (!literal_type) return NULL;
        ti_lhs = left_struct ? literal_type : other_type;
        ti_rhs = left_struct ? other_type : literal_type;
        checked_both_sides = true;
    }

    // x == insertcode c, where c is the code of a group, e.g the .struct of an assert(t.kind == .struct): a group compare
    if (!checked_both_sides && (binary->operator == TOKEN_DOUBLE_EQUAL || binary->operator == TOKEN_NOT_EQUAL)) {
        for (int side = 0; side < 2; side++) {
            AstExpr *insert = side == 0 ? binary->left : binary->right;
            AstIdentifier *from = NULL;
            if (insert->head.kind != AST_INSERT || !known_code(typer, ((AstInsert *)insert)->text, &from)) continue;
            if (!check_expression(typer, insert, NULL)) return NULL;
            AstExpr *value = code_unwrap(((AstInsert *)insert)->head.replacement);
            if (!value || value->head.kind != AST_ENUM_LITERAL) continue;
            AstEnumerator *group = ((AstEnumLiteral *)value)->enum_member;
            if (!group || !group->is_group) continue;
            AstExpr *other = side == 0 ? binary->right : binary->left;
            if (!check_expression(typer, other, NULL)) return NULL;
            AstExpr *in = group_comparison(typer, binary, other, group);
            if (!in) return NULL;
            Type *in_type = check_expression(typer, in, NULL);
            if (!in_type) return NULL;
            binary->head.replacement = in;
            return in_type;
        }
    }

    bool is_flags_operator = binary->operator == '|' || binary->operator == '&' || binary->operator == '^';
    if (is_comparison_operator(binary->operator) || is_flags_operator) {
        // If one of the two sides contains an enum literal then use the other side to provide a potential enum
        // context type so that we can have expressions like this: "if x == .Some_Enum"
        if (is_enum_values_expression(binary->left) || is_enum_values_expression(binary->right)) {
            bool enum_lit_is_lhs = is_enum_values_expression(binary->left);
            AstExpr *enum_side  = enum_lit_is_lhs ? binary->left  : binary->right;
            AstExpr *other_side = enum_lit_is_lhs ? binary->right : binary->left;

            Type *os_type = check_expression(typer, other_side, side_ctx);
            if (!os_type) return NULL;

            if (os_type->kind == TYPE_ENUM) {
                bool allow_group = typer->allow_enum_group;
                typer->allow_enum_group = binary->operator == TOKEN_DOUBLE_EQUAL || binary->operator == TOKEN_NOT_EQUAL;
                Type *es_type = check_expression(typer, enum_side, os_type);
                typer->allow_enum_group = allow_group;
                if (!es_type) return NULL;

                // x.kind == .expr: the kind is one of the values of the group
                if (enum_side->head.kind == AST_ENUM_LITERAL && ((AstEnumLiteral *)enum_side)->enum_member && ((AstEnumLiteral *)enum_side)->enum_member->is_group) {
                    AstExpr *in = group_comparison(typer, binary, other_side, ((AstEnumLiteral *)enum_side)->enum_member);
                    if (!in) return NULL;
                    Type *in_type = check_expression(typer, in, NULL);
                    if (!in_type) return NULL;
                    binary->head.replacement = in;
                    return in_type;
                }

                ti_lhs = enum_lit_is_lhs ? es_type : os_type;
                ti_rhs = enum_lit_is_lhs ? os_type : es_type;
                checked_both_sides = true;
            } else {
                // Check if we can concretize the enum literal with the ctx type
                Type *es_type = check_expression(typer, enum_side, side_ctx);
                if (!es_type) return NULL;

                ti_lhs = enum_lit_is_lhs ? es_type : os_type;
                ti_rhs = enum_lit_is_lhs ? os_type : es_type;
                checked_both_sides = true;
            }
        }
    }


    if (!checked_both_sides) {
        ti_lhs = check_expression(typer, binary->left, side_ctx);
        ti_rhs = check_expression(typer, binary->right, side_ctx);
    }

    if (!ti_lhs || !ti_rhs) return NULL;

    // A number written next to an optional is a number of its value, e.g the 3.25 of price == 3.25 for a price: ?f64
    if (is_optional_type(ti_lhs) != is_optional_type(ti_rhs)) {
        bool     left_optional = is_optional_type(ti_lhs);
        AstExpr *number        = left_optional ? binary->right : binary->left;
        Type    *inner         = optional_inner_type(left_optional ? ti_lhs : ti_rhs);
        if (is_number_literal(number) && is_primitive_type(inner->kind)) {
            Type *typed = check_expression(typer, number, inner);
            if (!typed) return NULL;
            if (left_optional) ti_rhs = typed; else ti_lhs = typed;
        }
    }

    // An operator of the program's own, e.g a + b of two Vector2
    {
        AstExpr *operands[2] = {binary->left, binary->right};
        Type    *types[2]    = {ti_lhs, ti_rhs};
        bool handled = false;
        Type *type = check_operator_call(typer, (AstExpr *)binary, binary->operator, operands, types, 2, &handled);
        if (handled) return type;

        // A struct only has the operators the program declares for it, and == and != member by member
        bool equality = binary->operator == TOKEN_DOUBLE_EQUAL || binary->operator == TOKEN_NOT_EQUAL;
        bool has_struct = (ti_lhs->kind == TYPE_STRUCT && may_have_operators(ti_lhs)) || (ti_rhs->kind == TYPE_STRUCT && may_have_operators(ti_rhs));
        if (has_struct && !equality && !is_optional_type(ti_lhs) && !is_optional_type(ti_rhs) && declarable_operator_name(binary->operator)) {
            report_missing_operator(typer, (Ast *)binary, binary->operator, types, 2);
            return NULL;
        }
    }

    TypeKind lhs = ti_lhs->kind;
    TypeKind rhs = ti_rhs->kind;

    // == and != of optionals are operators of optional.sd, so here it is another operator, e.g age < 36
    if (is_optional_type(ti_lhs) || is_optional_type(ti_rhs)) {
        Type *optional = is_optional_type(ti_lhs) ? ti_lhs : ti_rhs;
        bool  equality = binary->operator == TOKEN_DOUBLE_EQUAL || binary->operator == TOKEN_NOT_EQUAL;
        if (equality) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "Cannot compare a %s with a %s", text_bold(type_to_str(ti_lhs)), text_bold(type_to_str(ti_rhs)));
        } else {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "Only == and != work on a %s, as it may be empty", text_bold(type_to_str(optional)));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Use its value, e.g x.value() after checking x.hasValue(), or x ?? 0");
        }
        return NULL;
    }

    // A newtype only goes with itself, e.g Meters + Meters, or an untyped number, e.g distance * 2. The amount of a shift is any integer
    bool is_shift = binary->operator == TOKEN_BITWISE_SHIFT_LEFT || binary->operator == TOKEN_BITWISE_SHIFT_RIGHT;
    if (ti_lhs->newtype != ti_rhs->newtype && !(is_shift && rhs == TYPE_INTEGER && !ti_rhs->newtype)) {
        // A number written next to it is a number of the newtype, e.g distance == -4.0, and a string one a string of it,
        // e.g path == "build/out.exe"
        AstExpr *other_side = ti_lhs->newtype ? binary->right : binary->left;
        Type    *newtype    = ti_lhs->newtype ? ti_lhs : ti_rhs;
        bool string_literal = other_side->head.kind == AST_LITERAL && ((AstLiteral *)other_side)->kind == LITERAL_STRING && newtype->kind == TYPE_STRING;
        if ((is_number_literal(other_side) && is_primitive_type(newtype->kind)) || string_literal) {
            Type *typed = check_expression(typer, other_side, newtype);
            if (!typed) return NULL;
            if (other_side == binary->right) ti_rhs = typed; else ti_lhs = typed;
            lhs = ti_lhs->kind;
            rhs = ti_rhs->kind;
        }
    }
    if (ti_lhs->newtype != ti_rhs->newtype && !(is_shift && rhs == TYPE_INTEGER && !ti_rhs->newtype)) {
        Type *other = ti_lhs->newtype ? ti_rhs : ti_lhs;
        bool untyped = is_primitive_type(other->kind) && !other->newtype &&
                       (((TypePrimitive *)other)->kind == PRIMITIVE_UNTYPED_INT || ((TypePrimitive *)other)->kind == PRIMITIVE_UNTYPED_FLOAT);
        bool null_pointer = is_null_type(other) && (ti_lhs->newtype ? ti_lhs : ti_rhs)->kind == TYPE_POINTER;
        if (!untyped && !null_pointer) {
            Type *newtype = ti_lhs->newtype ? ti_lhs : ti_rhs;
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "Cannot use a %s with a %s", text_bold(type_to_str(ti_lhs)), text_bold(type_to_str(ti_rhs)));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "%s is a newtype, which only goes with itself. Cast the other side if it is meant, e.g x as %s", type_to_str(newtype), type_to_str(newtype));
            return NULL;
        }
    }

    if (lhs == TYPE_STRUCT && rhs == TYPE_STRUCT) {
        // Structs can be compared member by member with == and !=
        if (binary->operator != TOKEN_DOUBLE_EQUAL && binary->operator != TOKEN_NOT_EQUAL) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(binary), "Binary operation between two structs is not yet supported! Only == and != are");
            return NULL;
        }
        if (strcmp(type_identity(ti_lhs), type_identity(ti_rhs)) != 0) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(binary), "Cannot compare a %s with a %s", text_bold(type_to_str(ti_lhs)), text_bold(type_to_str(ti_rhs)));
            return NULL;
        }

        if (((TypeStruct *)ti_lhs)->node->is_union) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(binary), "Unions can't be compared with %s", binary->operator == TOKEN_DOUBLE_EQUAL ? "==" : "!=");
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Use a switch to see which variant it holds");
            return NULL;
        }

        AstIdentifier *bad_member = NULL;
        if (!struct_is_comparable((TypeStruct *)ti_lhs, &bad_member)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(binary), "Cannot compare %s with %s, as its member '%s' of type %s cannot be compared",
                text_bold(type_to_str(ti_lhs)), binary->operator == TOKEN_DOUBLE_EQUAL ? "==" : "!=", bad_member->name, type_to_str(bad_member->type));
            report_error_ast(typer->parser, LABEL_NOTE, NULL, "Numbers, bools, enums, pointers, strings and structs of those can be compared");
            return NULL;
        }
        return primitive_type(PRIMITIVE_BOOL);
    }

    if (strchr("+-*/", binary->operator)) {
        if (lhs == TYPE_INTEGER && rhs == TYPE_INTEGER) return biggest_type(ti_lhs, ti_rhs);
        if (lhs == TYPE_FLOAT   && rhs == TYPE_FLOAT)   return biggest_type(ti_lhs, ti_rhs);
        if (lhs == TYPE_FLOAT   && rhs == TYPE_INTEGER) return ti_lhs;
        if (lhs == TYPE_INTEGER && rhs == TYPE_FLOAT)   return ti_rhs;
        if ((lhs == TYPE_INTEGER && rhs == TYPE_ENUM) || (lhs == TYPE_ENUM && rhs == TYPE_INTEGER)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "Enums must be explicitly casted to integers before applying arithmetic on them");
            return NULL;
        }
    }
    
    // Flags of an enum flags are combined with | & ^, e.g options | .verbose
    if (is_flags_operator && (lhs == TYPE_ENUM || rhs == TYPE_ENUM)) {
        TypeEnum *flags = (TypeEnum *)(lhs == TYPE_ENUM ? ti_lhs : ti_rhs);
        if (!flags->node->is_flags) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "The operator '%c' is for the values of an enum flags, which %s isn't", binary->operator, text_bold(type_to_str((Type *)flags)));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Declare it as '%s :: enumflags { ... }' to combine its values", flags->identifier ? flags->identifier->name : "Name");
            return NULL;
        }
        if (lhs != TYPE_ENUM || rhs != TYPE_ENUM || !types_are_equal(ti_lhs, ti_rhs)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "The operator '%c' combines two values of the same enum flags. Here it has %s and %s", binary->operator, text_bold(type_to_str(ti_lhs)), text_bold(type_to_str(ti_rhs)));
            return NULL;
        }
        return ti_lhs;
    }

    if (is_bitwise_operator(binary->operator)) {
        if (lhs == TYPE_INTEGER && rhs == TYPE_INTEGER) return biggest_type(ti_lhs, ti_rhs);
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "The operator '%s' is only for integers. Here it has %s and %s", token_type_to_str((TokenType) binary->operator), type_to_str(ti_lhs), type_to_str(ti_rhs));
        return NULL;
    }

    if (strchr("&|", binary->operator)) {
        if (lhs == TYPE_INTEGER && rhs == TYPE_INTEGER) return biggest_type(ti_lhs, ti_rhs);
        if (lhs == TYPE_FLOAT   && rhs == TYPE_FLOAT)   return biggest_type(ti_lhs, ti_rhs);
        if (lhs == TYPE_FLOAT   && rhs == TYPE_INTEGER) return ti_lhs;
        if (lhs == TYPE_INTEGER && rhs == TYPE_FLOAT)   return ti_rhs;
        if ((lhs == TYPE_INTEGER && rhs == TYPE_ENUM) || (lhs == TYPE_ENUM && rhs == TYPE_INTEGER)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)binary, "Enums must be explicitly casted to integers before applying arithmetic on them");
            return NULL;
        }
    }

    if (binary->operator == '%') {
        if (lhs == TYPE_INTEGER && rhs == TYPE_INTEGER) return biggest_type(ti_lhs, ti_rhs);
    }

    if (is_boolean_operator(binary->operator)) {
        if (lhs == TYPE_BOOL && rhs == TYPE_BOOL)       return primitive_type(PRIMITIVE_BOOL);
    }

    if (is_comparison_operator(binary->operator)) {
        if (lhs == TYPE_BOOL && rhs == TYPE_BOOL) {
            if (binary->operator == TOKEN_DOUBLE_EQUAL || binary->operator == TOKEN_NOT_EQUAL) {
                return primitive_type(PRIMITIVE_BOOL);   
            }
        }

        if (lhs == TYPE_INTEGER && rhs == TYPE_INTEGER) return primitive_type(PRIMITIVE_BOOL);
        if (lhs == TYPE_INTEGER && rhs == TYPE_FLOAT)   return primitive_type(PRIMITIVE_BOOL);
        if (lhs == TYPE_FLOAT   && rhs == TYPE_FLOAT)   return primitive_type(PRIMITIVE_BOOL);
        if (lhs == TYPE_FLOAT   && rhs == TYPE_INTEGER) return primitive_type(PRIMITIVE_BOOL);
        if (lhs == TYPE_POINTER && rhs == TYPE_POINTER) return primitive_type(PRIMITIVE_BOOL);

        // A function value with null, e.g 'if mux.notFound != null', as a member of a struct of functions can be unset
        bool is_equality = binary->operator == TOKEN_DOUBLE_EQUAL || binary->operator == TOKEN_NOT_EQUAL;
        if (is_equality && ((lhs == TYPE_FUNCTION && is_null_type(ti_rhs)) || (is_null_type(ti_lhs) && rhs == TYPE_FUNCTION))) {
            return primitive_type(PRIMITIVE_BOOL);
        }
        // An interface with null: if it has a value
        if (is_equality && ((is_interface_type(ti_lhs) && is_null_type(ti_rhs)) || (is_null_type(ti_lhs) && is_interface_type(ti_rhs)))) {
            return primitive_type(PRIMITIVE_BOOL);
        }

        if (lhs == TYPE_ENUM    && rhs == TYPE_ENUM) {
            if (strcmp(type_identity(ti_lhs), type_identity(ti_rhs)) == 0) {
                return primitive_type(PRIMITIVE_BOOL);
            }
        }
        if (lhs == TYPE_ENUM    && rhs == TYPE_INTEGER) return primitive_type(PRIMITIVE_BOOL);
        if (lhs == TYPE_INTEGER && rhs == TYPE_ENUM)    return primitive_type(PRIMITIVE_BOOL);

        if (lhs == TYPE_STRING && rhs == TYPE_STRING)   return primitive_type(PRIMITIVE_BOOL);

        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(binary), "Type '%s' and '%s' are not comparable with operator '%s'", type_to_str(ti_lhs), type_to_str(ti_rhs), token_type_to_str(binary->operator));
        return NULL;
    }

    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(binary), "Type '%s' and '%s' is not compatible with operator %s\n", type_to_str(ti_lhs), type_to_str(ti_rhs), token_type_to_str(binary->operator));
    return NULL;
}

Type *check_unary(Typer *typer, AstUnary *unary, Type *ctx_type) {
    typer->checking_place = unary->operator == OP_ADDRESS_OF; // &xs[i] is the address of the element in the collection

    // &{1, 2} where a *Point is wanted: the literal is a Point
    Type *inner_ctx = ctx_type;
    if (unary->operator == OP_ADDRESS_OF) {
        inner_ctx = ctx_type && ctx_type->kind == TYPE_POINTER ? ((TypePointer *)ctx_type)->pointer_to : NULL;
    }
    Type *expr_type = check_expression(typer, unary->expr, inner_ctx);
    if (!expr_type) return NULL;

    TypeKind type_kind = expr_type->kind;

    if (unary->operator == OP_NOT) {
        if (!check_condition_type(typer, unary->expr, expr_type)) return NULL; // !p of a pointer is p == null
        return primitive_type(PRIMITIVE_BOOL);
    }

    if (unary->operator == OP_BITWISE_NOT) {
        if (type_kind == TYPE_ENUM && ((TypeEnum *)expr_type)->node->is_flags) return expr_type; // All the other flags
        if (type_kind != TYPE_INTEGER) { // Maybe give a warning when not applying bitwise not to an integer?
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(unary->expr), "Operator '~' expects expression to be an integer type. Got type %s\n", type_to_str(expr_type));
            return NULL;
        };

        return expr_type;
    } 

    if (unary->operator == OP_UNARY_MINUS) {
        // -v with an operator - of the program, e.g of a Vector2
        AstExpr *operands[1] = {unary->expr};
        Type    *types[1]    = {expr_type};
        bool handled = false;
        Type *type = check_operator_call(typer, (AstExpr *)unary, '-', operands, types, 1, &handled);
        if (handled) return type;
        if (expr_type->kind == TYPE_STRUCT && may_have_operators(expr_type)) {
            report_missing_operator(typer, (Ast *)unary, '-', types, 1);
            return NULL;
        }

        if (type_kind != TYPE_INTEGER && type_kind != TYPE_FLOAT && type_kind != TYPE_ENUM) { // Maybe give a warning when applying unary minus to an enum??? Seems kinda strange
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(unary->expr), "Type mismatch. Operator '-' is not applicative on expression of type '%s'\n", type_to_str(expr_type));
            return NULL;
        };

        return expr_type;
    }

    if (unary->operator == OP_SPREAD) {
        if (type_kind != TYPE_ARRAY && type_kind != TYPE_VARIADIC) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(unary->expr), "Operator '...' expects expression to be a slice or a variadic parameter. Got type %s\n", type_to_str(expr_type));
            return NULL;
        }

        unary->head.head.flags |= AST_FLAG_EXPR_IS_SPREADED;

        return expr_type;
    }

    if (unary->operator == OP_ADDRESS_OF) {
        bool lvalue = false;
        if (unary->expr->head.kind == AST_LITERAL && ((AstLiteral *)(unary->expr))->kind == LITERAL_IDENTIFIER) {
            lvalue = true;
        }
        else if (unary->expr->head.kind == AST_ARRAY_ACCESS) {
            lvalue = true;
        }
        else if (unary->expr->head.kind == AST_MEMBER_ACCESS) {
            lvalue = true;
        }
        else if (unary->head.head.flags & AST_FLAG_COMPILER_GENERATED) {
            // e.g the receiver of make_map().set(k, v). The value is put in a temporary, and its address is passed
            lvalue = true;
        }
        else if (is_addressable_literal(unary->expr)) {
            // &Point{1, 2}, &[1, 2, 3] or &5: the literal is put in a hidden variable of the function, whose address it is
            if (is_untyped_type(expr_type)) expr_type = solidify_untyped_expr(unary->expr, expr_type);
            lvalue = true;

            // In a loop it is the same variable each time around, e.g each of 'for i in 0..3 { ps.add(&P{i}); }' points to the last P
            if (typer->enclosing_loop && !(unary->head.head.flags & AST_FLAG_WARNED)) {
                unary->head.head.flags |= AST_FLAG_WARNED;
                report_error_ast(typer->parser, LABEL_WARNING, (Ast *)unary, "In a loop, the address of a literal is the same each time around, as the literal is one hidden variable of the function");
                report_error_ast(typer->parser, LABEL_HINT, NULL, "To get a new one each time, make it with new, e.g p := new(%s); *p = ...;", type_to_str(expr_type));
            }
        }

        if (!(unary->head.head.flags & AST_FLAG_COMPILER_GENERATED)) {
            AstFunctionDefn *readonly = readonly_self_place(typer, unary->expr);
            if (!readonly) readonly = readonly_self_method(typer, unary->expr);
            if (readonly) {
                StringBuilder sb = sb_init(32);
                append_place_text(&sb, unary->expr);

                report_readonly_self(typer, (Ast *)unary, readonly, "take the address of", unary->expr);
                report_error_ast(typer->parser, LABEL_NOTE, NULL, "The pointer could be used to change self. Copy the value into a local instead e.g copy := %s", sb_to_string(&sb));
                return NULL;
            }
        }

        if (!lvalue) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(unary->expr), "Expression is not an addressable value (lvalue)");
            return NULL;
        }

        TypePointer *ptr = generate_pointer_to_type(typer->parser, expr_type);
        return (Type *)(ptr);
    }

    if (unary->operator == OP_POINTER_DEREFERENCE) {
        if (expr_type->kind != TYPE_POINTER) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(unary->expr), "Invalid pointer dereference. Expression has type %s", type_to_str(expr_type));
            return NULL;
        }

        Type *points_to = ((TypePointer *)(expr_type))->pointer_to;
        return points_to;
    }

    report_error_ast(typer->parser, LABEL_ERROR, (Ast *) unary, "Compiler Error: Typechecking unknown unary operator");
    return NULL;
}

bool can_cast_implicitly(Type *from, Type *to) {
    // Only when every value fits: a signed integer into a signed one at least as big, an unsigned one into an unsigned one
    // at least as big, or into a signed one that is bigger. Anything else, e.g i64 to i32, u64 to i64 or i32 to u64, is
    // written with 'as'. An untyped number fits when its value does, which is checked where it is used
    if (from->kind == TYPE_INTEGER && to->kind == TYPE_INTEGER) {
        PrimitiveKind from_kind = ((TypePrimitive *)from)->kind;
        if (from_kind == PRIMITIVE_UNTYPED_INT) return true;
        bool from_signed = is_signed_integer(from);
        bool to_signed   = is_signed_integer(to);
        if (from_signed == to_signed) return from->size <= to->size;
        if (!from_signed && to_signed) return from->size < to->size;
        return false;
    }
    if (from->kind == TYPE_FLOAT   && to->kind == TYPE_FLOAT)   return from->size <= to->size;

    // Allow untyped integers to cast to floats
    if (from->kind == TYPE_INTEGER && to->kind == TYPE_FLOAT) {
        return ((TypePrimitive *)from)->kind == PRIMITIVE_UNTYPED_INT;
    }
    if (from->kind == TYPE_FLOAT && to->kind == TYPE_INTEGER) {
        return ((TypePrimitive *)to)->kind == PRIMITIVE_UNTYPED_INT;
    }

    if (from->kind == TYPE_BOOL   && to->kind == TYPE_BOOL) return true;
    if (from->kind == TYPE_STRING && to->kind == TYPE_STRING) return true;

    return false;
}

bool can_cast_explicitly(Type *from, Type *to) {
    // A newtype and the type it is made of, e.g m as f64 and 2.5 as Meters, or two newtypes of the same type
    if (from->newtype || to->newtype) {
        Type *from_base = from->newtype ? from->newtype_base : from;
        Type *to_base   = to->newtype   ? to->newtype_base   : to;
        if (types_are_equal(to_base, from_base)) return true;
        return can_cast_explicitly(from_base, to_base);
    }

    if (from->kind == TYPE_INTEGER && to->kind == TYPE_INTEGER) return true;
    if (from->kind == TYPE_INTEGER && to->kind == TYPE_FLOAT) return true;
    if (from->kind == TYPE_INTEGER && to->kind == TYPE_BOOL) return true;
    if (from->kind == TYPE_INTEGER && to->kind == TYPE_ENUM) return true;

    if (from->kind == TYPE_FLOAT   && to->kind == TYPE_FLOAT) return true;
    if (from->kind == TYPE_FLOAT   && to->kind == TYPE_INTEGER) return true;
    if (from->kind == TYPE_FLOAT   && to->kind == TYPE_BOOL) return true;

    if (from->kind == TYPE_ENUM    && to->kind == TYPE_INTEGER) return true;
    if (from->kind == TYPE_ENUM    && to->kind == TYPE_ENUM) {
        return strcmp(type_identity(from), type_identity(to)) == 0;
    }

    if (from->kind == TYPE_BOOL    && to->kind == TYPE_INTEGER) return true;
    // Note: bool -> float is intentionally not allowed. Cast to an integer first

    if (from->kind == TYPE_POINTER && to->kind == TYPE_INTEGER) return true;    // address to a u64 number
    if (from->kind == TYPE_POINTER && to->kind == TYPE_BOOL) return true;       // null pointer = false, otherwise = true

    // if (from->kind == TYPE_POINTER && to->kind == TYPE_STRING) {
    //     TypePointer *from_ptr = (TypePointer *)from;
    //     if (from_ptr->pointer_to->kind == TYPE_INTEGER && ((TypePrimitive *)from_ptr->pointer_to)->kind == PRIMITIVE_U8) {
    //         return true;     // allow string to *u8
    //     }
    //     if (from_ptr->pointer_to->kind == TYPE_INTEGER && ((TypePrimitive *)from_ptr->pointer_to)->kind == PRIMITIVE_CHAR) {
    //         return true;     // allow string to *char
    //     }
    // }
    if (from->kind == TYPE_STRING && to->kind == TYPE_POINTER) {
        TypePointer *to_ptr = (TypePointer *)to;
        if (to_ptr->pointer_to->kind == TYPE_INTEGER && ((TypePrimitive *)to_ptr->pointer_to)->kind == PRIMITIVE_U8) {
            return true;     // allow string to *u8
        }
        if (to_ptr->pointer_to->kind == TYPE_INTEGER && ((TypePrimitive *)to_ptr->pointer_to)->kind == PRIMITIVE_CHAR) {
            return true;     // allow string to *u8
        }
    }

    if (from->kind == TYPE_POINTER && to->kind == TYPE_POINTER) {
        // Allow any pointers to cast to any other pointer
        return true;
    }

    // A function is its address, e.g 'f.function as (request: *Request)' of attributedFunctions(). The program says its type
    if (from->kind == TYPE_POINTER && to->kind == TYPE_FUNCTION) return true;
    if (from->kind == TYPE_FUNCTION && to->kind == TYPE_POINTER) return true;

    if (from->kind == TYPE_STRUCT && to->kind == TYPE_STRUCT) {
        // Allow C-like downcasts of one struct to another for c-like inheritence
        // @Improvement: We probably want to limit this or have a different mechanism that would be more type-safe.
        //               e.g only allowing a downcast if the target struct is embedding the source struct
        return true;
    }

    if (from->kind == TYPE_ANY || to->kind == TYPE_ANY) {
        // Allow the "any" type to be casted to whatever
        return true;
    }

    return false;
}

// An integer written in the program, e.g 7 or -1
static bool is_integer_literal_value(AstExpr *expr) {
    if (expr->head.kind == AST_UNARY && ((AstUnary *)expr)->operator == OP_UNARY_MINUS) return is_integer_literal_value(((AstUnary *)expr)->expr);
    return expr->head.kind == AST_LITERAL && ((AstLiteral *)expr)->kind == LITERAL_INTEGER;
}

static long long integer_literal_value(AstExpr *expr) {
    if (expr->head.kind == AST_UNARY) return -integer_literal_value(((AstUnary *)expr)->expr);
    return ((AstLiteral *)expr)->as.value.integer;
}

// If the number is a value of the enum: one of its values, or for an enum flags, a combination of its flags
static bool is_enum_value(TypeEnum *type, long long value) {
    AstEnum *node = type->node;
    long long flags = 0;
    for (int i = 0; i < node->enumerators.count; i++) {
        AstEnumerator *e = ((AstEnumerator **)node->enumerators.items)[i];
        if (e->value == value) return true;
        flags |= e->value;
    }
    return node->is_flags && (value & ~flags) == 0;
}

Type *check_cast(Typer *typer, AstCast *cast, Type *ctx_type) {
    (void)ctx_type; // A cast says its type

    cast->cast_to = resolve_type(typer, cast->cast_to);
    if (!cast->cast_to) return NULL;
    Type *wanted_type = cast->cast_to;

    Type *expr_type = check_expression(typer, cast->expr, NULL);
    if (!expr_type) return NULL;

    // An interface as a pointer to the type of its value, e.g s as *Circle. It throws a Panic when it is another type,
    // and with 'c, ok :=' it gives if it is that type instead
    if (is_interface_type(expr_type) && wanted_type->kind != TYPE_ANY) {
        TypeStruct *interface = (TypeStruct *) expr_type;
        if (cast->is_type_test) return primitive_type(PRIMITIVE_BOOL);   // Made by check_interface_switch
        if (wanted_type->kind != TYPE_POINTER) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)cast, "A %s is a pointer to a value, so 'as' gives a pointer, e.g %s as *%s", interface->head.name, "s", type_to_str(wanted_type));
            return NULL;
        }
        char why[512];
        if (interface_mismatch(typer, interface, wanted_type, why, sizeof(why))) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)cast, "A %s is never a %s", interface->head.name, type_to_str(wanted_type));
            report_error_ast(typer->parser, LABEL_HINT, NULL, "%s", why);
            return NULL;
        }
        cast->cast_to = wanted_type;
        if (cast->with_ok) {
            DynamicArray types = da_init(2, sizeof(Type *));
            Type *bool_type = primitive_type(PRIMITIVE_BOOL);
            da_append(&types, wanted_type);
            da_append(&types, bool_type);
            return (Type *) make_tuple_type_from_type_list(typer, types);
        }
        return wanted_type;
    }
    // An error as the error type of its own that it was made as, e.g err as *QueryError. It looks at the causes too, like
    // err.is(QueryError). It throws a Panic when there is none, and with 'q, ok :=' it gives if there is one instead
    if (is_error_type(typer, expr_type) && wanted_type->kind == TYPE_POINTER && !is_error_type(typer, wanted_type) &&
        ((TypePointer *)wanted_type)->pointer_to->kind == TYPE_STRUCT) {
        if (!is_embedding_error_type(typer, wanted_type)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)cast, "An error is never a %s", text_bold(type_to_str(wanted_type)));
            hint_error_embed(typer, expr_type, wanted_type);
            return NULL;
        }
        cast->cast_to       = wanted_type;
        cast->is_error_cast = true;
        if (cast->is_type_test) return primitive_type(PRIMITIVE_BOOL);   // Made by check_error_switch
        if (cast->with_ok) {
            DynamicArray types = da_init(2, sizeof(Type *));
            Type *bool_type = primitive_type(PRIMITIVE_BOOL);
            da_append(&types, wanted_type);
            da_append(&types, bool_type);
            return (Type *) make_tuple_type_from_type_list(typer, types);
        }
        return wanted_type;
    }
    cast->with_ok = false;

    if (!can_cast_explicitly(expr_type, wanted_type)) {
        report_error_ast(typer->parser, LABEL_ERROR, (Ast *)cast, "Invalid Cast: Type %s can not be casted to %s", type_to_str(expr_type), type_to_str(wanted_type));
        if (expr_type->kind == TYPE_BOOL && wanted_type->kind == TYPE_FLOAT) {
            report_error_ast(typer->parser, LABEL_NOTE, NULL, "Booleans can not be casted directly to floats. Cast to an integer first, e.g. `(value as int) as %s`", type_to_str(wanted_type));
        }
        return NULL;
    }

    // A number written in the program as an enum, e.g 9 as Color, is checked here. Other numbers are checked when the program
    // runs (emit_enum_value_check)
    if (wanted_type->kind == TYPE_ENUM && expr_type->kind != TYPE_ENUM && is_integer_literal_value(cast->expr)) {
        long long value = integer_literal_value(cast->expr);
        if (!is_enum_value((TypeEnum *)wanted_type, value)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)cast, "%lld isn't a value of %s", value, type_to_str(wanted_type));
            report_error_ast(typer->parser, LABEL_NOTE, (Ast *)((TypeEnum *)wanted_type)->node, "Here are its values");
            return NULL;
        }
    }

    // An untyped number is folded and gets a type it fits in, e.g (68719476736 / 4096) as u64 is 16777216 before it is converted
    if (is_untyped_type(expr_type)) {
        cast->expr = fold_untyped_integer(typer, cast->expr);
        Type *solidified_type = solidify_untyped_expr(cast->expr, expr_type);
        cast->expr->type = solidified_type;
    }

    if (expr_type->kind != TYPE_ANY && wanted_type->kind == TYPE_ANY) {
        // Reserve space for boxing the value
        reserve_space_for_runtime_any_value(typer, expr_type);
    }

    cast->cast_to = wanted_type;

    return wanted_type;
}

static bool is_capture_of(AstFunctionDefn *lambda, AstIdentifier *ident) {
    for (int i = 0; i < lambda->captures.count; i++) {
        if (((AstIdentifier **)lambda->captures.items)[i] == ident) return true;
    }
    return false;
}

static void add_capture(AstFunctionDefn *lambda, AstIdentifier *ident) {
    if (is_capture_of(lambda, ident)) return;
    if (lambda->captures.items == NULL) lambda->captures = da_init(2, sizeof(AstIdentifier *));
    da_append(&lambda->captures, ident);
}

bool is_non_constant_identifier_found_inside_current_function(Typer *typer, AstIdentifier *ident) {
    AstIdentifier *declared = ident->imported_from ? ident->imported_from : ident;
    if (declared->flags & IDENTIFIER_IS_GLOBAL) return true;
    if (ident->flags & IDENTIFIER_IS_CONSTANT) return true;

    AstFunctionDefn *home = ident->scope ? ident->scope->enclosing_function : NULL;
    AstFunctionDefn *current = typer->enclosing_function;
    if (current == NULL || current == home) return true;

    // A lambda can use the locals of the functions around it: each lambda between them captures a copy (docs/closures.md).
    // A lambda for an Expr<F> doesn't capture, as the values are put in its tree
    AstFunctionDefn *lambda = current;
    while (lambda && lambda != home) {
        if (!lambda->is_lambda) return false;   // A function declared with :: in a function doesn't capture
        lambda = lambda->parent_function;
    }
    if (lambda != home) return false;
    for (lambda = current; lambda != home; lambda = lambda->parent_function) {
        add_capture(lambda, ident);
    }
    return true;
}

// The local that a place is part of, e.g p of p.x = 1 of a struct p, or NULL when it is through a pointer
static AstIdentifier *place_variable(Typer *typer, AstExpr *place) {
    while (true) {
        if (place->head.kind == AST_MEMBER_ACCESS) {
            AstExpr *left = ((AstMemberAccess *)place)->left;
            if (!left->type || left->type->kind == TYPE_POINTER) return NULL;
            place = left;
        } else if (place->head.kind == AST_ARRAY_ACCESS) {
            AstExpr *left = ((AstArrayAccess *)place)->left;
            if (!left->type || left->type->kind != TYPE_ARRAY || ((TypeArray *)left->type)->array_kind != ARRAY_FIXED) return NULL;
            place = left;
        } else {
            break;
        }
    }
    if (!is_literal_identifier(place)) return NULL;
    return lookup_from_scope(typer->parser, typer->current_scope, ((AstLiteral *)place)->as.value.identifier.name);
}

// An assignment to a capture of the lambda, which is a copy, is an error
static bool check_not_capture(Typer *typer, AstExpr *place) {
    AstFunctionDefn *lambda = typer->enclosing_function;
    if (!lambda || lambda->captures.count == 0) return true;
    AstIdentifier *variable = place_variable(typer, place);
    if (!variable || !is_capture_of(lambda, variable)) return true;
    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)place, "'%s' is a copy in the lambda, it can't be assigned", variable->name);
    report_error_ast(typer->parser, LABEL_HINT, NULL, "To change the variable, capture a pointer to it, e.g p := &%s; and assign *p", variable->name);
    return false;
}

Type *check_literal(Typer *typer, AstLiteral *literal, Type *ctx_type) {
    bool as_type_base = typer->type_name_as_base;
    typer->type_name_as_base = false;
    switch (literal->kind) {
    case LITERAL_INTEGER: {
        // A character e.g 'a' is a char, unless a number of another type is wanted, e.g 'ch == ' '' with ch a u8
        bool is_character = literal->as.flags & VALUE_IS_CHARACTER;
        if (is_character && (!ctx_type || (ctx_type->kind != TYPE_INTEGER && ctx_type->kind != TYPE_FLOAT) || is_untyped_type(ctx_type))) {
            return primitive_type(PRIMITIVE_CHAR);
        }

        if (ctx_type) {

            // Try and coerce the integer literal into the context type

            // Statically cast untyped integer literals into a float literal to avoid run-time casting
            if (ctx_type->kind == TYPE_FLOAT) {
                double float_value = (double) literal->as.value.integer;
    
                literal->kind              = LITERAL_FLOAT;
                literal->as.value.floating = float_value;
                literal->head.type         = ctx_type;

                return ctx_type;
            }

            if (ctx_type->kind == TYPE_ANY) {
                // An int, or a bigger type when the value doesn't fit, e.g print("%", 68719476736)
                return solidify_untyped_expr((AstExpr *)literal, primitive_type(PRIMITIVE_UNTYPED_INT));
            }

            if (ctx_type->kind == TYPE_INTEGER) {
                return ctx_type;
            }

            // We couldn't coerce the integer type to the context type. Fallback to an untyped literal
        }

        return primitive_type(PRIMITIVE_UNTYPED_INT);
    }
    case LITERAL_FLOAT:     return (ctx_type && ctx_type->kind == TYPE_FLOAT)   ? ctx_type : primitive_type(PRIMITIVE_FLOAT);
    case LITERAL_BOOLEAN:   return (ctx_type && ctx_type->kind == TYPE_BOOL)    ? ctx_type : primitive_type(PRIMITIVE_BOOL);
    case LITERAL_NULL:      return (Type *) type_defn_null_ptr;
    case LITERAL_STRING: {
        if (type_defn_string->struct_defn == NULL) {
            Type *ok = resolve_type(typer, (Type *) type_defn_string);
            if (!ok) return NULL;
        }
        if (typer->enclosing_function) {
            reserve_temporary_storage(typer->enclosing_function, 16);
        }
        // Where a c.string is wanted, e.g puts("Hello"), a string literal is one: its bytes end with a 0
        if (ctx_type && is_c_string_type(ctx_type)) return ctx_type;
        return (ctx_type && ctx_type->kind == TYPE_STRING) ? ctx_type : (Type *) type_defn_string;
    }
    case LITERAL_IDENTIFIER: {
        char   *ident_name   = literal->as.value.identifier.name;
        AstIdentifier *ident = NULL;
        if (literal->as.value.identifier.resolved_identifier) {
            // Already resolved e.g the declaration of a qualified name like math.sin
            ident = literal->as.value.identifier.resolved_identifier;
        }
        else if (typer->current_scope->belongs_to_struct) {
            AstStruct *holder = typer->current_scope->belongs_to_struct;
            ident = lookup_from_scope(typer->parser, holder->static_members, ident_name);

            // Another constant of an instance of a generic struct e.g 'Rainbow :: [Red, Green, Blue];'
            if (ident && holder->generic_struct && find_identifier_in_scope(holder->static_members, ident_name) == ident) {
                if (!check_instance_constant(typer, holder, ident, NULL)) return NULL;
            }
        } else {
            ident = lookup_from_scope(typer->parser, typer->current_scope, ident_name);
        }

        // The collections and slices.sd are below errors.sd and assert.sd in the prelude, so they don't import them, but
        // call their panics and assert by name, e.g panicEmptyOptional() of value(). An instance of Optional<T> is
        // checked where it is used, which sees them anyway
        AstFile *errors_file = typer->parser->errors_file;
        AstFile *assert_file = typer->parser->assert_file;
        AstFile *calling_file = literal->head.head.file;
        bool below_errors = calling_file && ((calling_file->ns && calling_file->ns == typer->parser->collections_ns) ||
                                             (typer->parser->slices_file_path && calling_file->absolute_path && strcmp(calling_file->absolute_path, typer->parser->slices_file_path) == 0));
        if (ident == NULL && errors_file && below_errors) ident = find_identifier_in_scope(errors_file->scope, ident_name);
        if (ident == NULL && assert_file && below_errors) ident = find_identifier_in_scope(assert_file->scope, ident_name);

        if (ident == NULL) {
            if (!is_poisoned_name(typer->parser, ident_name)) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Undeclared identifier '%s'", ident_name);
                if (strcmp(ident_name, "it") == 0) report_error_ast(typer->parser, LABEL_HINT, NULL, "A loop names its value, e.g 'for x in xs { ... }' or 'for i in 0..10 { ... }'. There is no implicit 'it'");
            }

            // Inside a method declared in a struct, the members are only reached through self
            for (AstFunctionDefn *func = typer->enclosing_function; func; func = func->parent_function) {
                if (func->self_struct && get_struct_member(func->self_struct, ident_name)) {
                    report_error_ast(typer->parser, LABEL_HINT, NULL, "'%s' is a member of '%s'. Members are reached through self, e.g self.%s", ident_name, func->self_struct->identifier->name, ident_name);
                    break;
                }
            }
            return NULL;
        }

        if (is_poisoned(ident)) return NULL; // Its declaration has an error, which is reported

        if (ident->flags & IDENTIFIER_IS_NAMESPACE) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "'%s' is a namespace, not a value", ident->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Use one of its declarations e.g %s.name", ident->name);
            return NULL;
        }
        if (ident->flags & IDENTIFIER_IS_AMBIGUOUS) {
            AstIdentifier *first = ((AstIdentifier **)ident->ambiguous.items)[0];
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "'%s' is ambiguous. It is declared in more than one of the namespaces you use", ident->name);
            for (int i = 0; i < ident->ambiguous.count; i++) {
                AstIdentifier *candidate = ((AstIdentifier **)ident->ambiguous.items)[i];
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)candidate, "In '%s'", namespace_of(candidate));
            }
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Write it with its namespace e.g %s.%s", namespace_of(first), ident->name);
            return NULL;
        }

        // A constant of another file might not have been checked yet. A name from an import or another file of the namespace is a copy of the declared one
        AstIdentifier *declared = ident->imported_from ? ident->imported_from : ident;
        // Constants at the top of a file can be used anywhere, also before they are declared, e.g by a function above them
        AstFile *used_in   = literal->head.head.file ? literal->head.head.file : typer->current_file;
        bool     top_level = declared->head.file && (declared->scope == declared->head.file->scope || find_identifier_in_scope(declared->head.file->scope, declared->name) == declared);
        bool is_variable_on_top = top_level && declared->decl && !(declared->decl->flags & (DECLARATION_CONSTANT | DECLARATION_IS_FUNCTION_PARAMETER | DECLARATION_IS_STRUCT_MEMBER)); // A global variable
        if (declared->head.file && (declared->head.file != used_in || top_level) && declared->decl && ((declared->decl->flags & DECLARATION_CONSTANT) || is_variable_on_top) && !(declared->flags & IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN)) {
            bool ok = check_declaration_of(typer, declared);
            if (!ok) return NULL;
            if (ident->imported_from) {
                ident->type  = ident->imported_from->type;
                ident->value = ident->imported_from->value;
                ident->flags |= ident->imported_from->flags & (IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_GLOBAL);
            }
        }

        if (!is_non_constant_identifier_found_inside_current_function(typer, ident)) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "Undeclared identifier '%s'", ident->name);
            if (typer->enclosing_function->is_lambda) {
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)typer->enclosing_function, "A lambda can only use the variables of the functions around it through lambdas, not through a function declared with ::");
            } else {
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)typer->enclosing_function, "If you intended to use identifier '%s' inside this function then specify it as a parameter", ident->name, typer->enclosing_function->identifier->name);
            }
            return NULL;
        }

        bool needs_ordering_check = true;

        if (ident->flags & IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN) {
            needs_ordering_check = false;
        }

        // Global variables can be used by any function, also one above them
        if (declared->flags & IDENTIFIER_IS_GLOBAL) {
            needs_ordering_check = false;
        }

        // And constants at the top of a file, by a function above them. They were checked above
        if (top_level && typer->enclosing_function && declared->decl && (declared->decl->flags & DECLARATION_CONSTANT) && (declared->flags & IDENTIFIER_IS_RESOLVED)) {
            needs_ordering_check = false;
        }

        // So can the names of structs and enums, e.g 'state := State.idle;' above 'State :: enum {...}'
        if (declared->flags & (IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_NAME_OF_STRUCT)) {
            needs_ordering_check = false;
        }

        // Types can be used before they are declared e.g Hue.Red before 'Hue :: Color;'
        if (ident->flags & IDENTIFIER_IS_TYPE_ALIAS) {
            needs_ordering_check = false;

            bool ok = check_declaration_of(typer, ident);
            if (!ok) return NULL;
        }

        if (needs_ordering_check) {
            bool unresolved = !(ident->flags && IDENTIFIER_IS_RESOLVED);
            if (unresolved && is_poisoned(ident)) return NULL;   // e.g declared by an insertcode whose code has an error, which is reported
            if (is_a_before_b((Ast *) literal, (Ast *) ident) || unresolved) {
                report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "'%s' is used before its declared", ident->name);
                report_error_ast(typer->parser, LABEL_NOTE, (Ast *)(ident), "'%s' is being declared here", ident->name);
                return NULL;
            }
        }

        if (!ident->type) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Compiler Error: '%s' is unresolved", ident->name);
            return NULL;
        }
        index_identifier_use((Ast *)literal, ident);
        // Its value is used, unless it is the place of 'x = value', which only gives it one
        if (!(typer->current_place && typer->plain_assignment_target)) ident->is_read = true;

        if (ident->type->kind == TYPE_FUNCTION && is_generic_function(((TypeFunction *)ident->type)->node) && !typer->checking_callee) {
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)(literal), "Generic function '%s' can only be called, not used as a value", ident->name);
            report_error_ast(typer->parser, LABEL_HINT, NULL, "Wrap it in a non-generic function that calls it with the types you need, e.g (a, b: int) -> int { return %s(a, b); }", ident->name);
            return NULL;
        }
        bool as_callee = typer->checking_callee;
        typer->checking_callee = false;

        // A function used as a value before it is checked, e.g 'd.execute = execute;' above 'execute :: (sql: c.string) ...'.
        // The names in its signature are resolved where it is declared, so the function types can be compared
        if (ident->type->kind == TYPE_FUNCTION && (declared->flags & IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN)) {
            AstFunctionDefn *func = ((TypeFunction *)ident->type)->node;
            if (func && !as_callee && !(func->head.head.flags & AST_FLAG_IS_TYPE_CHECKED) && !is_generic_function(func)) {
                Typer saved_state = *typer;
                typer->current_file  = func->head.head.file ? func->head.head.file : typer->current_file;
                typer->current_scope = func->body ? func->body : typer->current_scope;
                bool ok = true;
                for (int i = 0; ok && i < func->parameters.count; i++) {
                    AstIdentifier *param = ((AstIdentifier **)func->parameters.items)[i];
                    if (param->type == NULL) continue; // Inferred from its default value when the function is checked
                    Type *resolved = resolve_type(typer, param->type);
                    if (resolved) param->type = resolved;
                    else ok = false;
                }
                for (int i = 0; ok && i < func->return_types.count; i++) {
                    Type **return_type_ptr = &((Type **)func->return_types.items)[i];
                    Type *resolved = resolve_type(typer, *return_type_ptr);
                    if (resolved) *return_type_ptr = resolved;
                    else ok = false;
                }
                DynamicArray stack = typer->enclosing_function_stack;
                typer_restore_state(typer, saved_state);
                typer->enclosing_function_stack = stack;
                if (!ok) return NULL;
            }
        }

        report_if_deprecated(typer, ident, (Ast *)literal);

        // Save the resolved identifier on the literal
        literal->as.value.identifier.resolved_identifier = ident;

        // A type where a value is wanted is its descriptor, e.g 't := User;'. On the left of a member access, or called, it stays the type
        bool names_type = (declared->flags & (IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_NAME_OF_ENUM)) || (ident->flags & IDENTIFIER_IS_TYPE_ALIAS);
        if (names_type && !as_type_base && !as_callee && !is_error_kind_type(typer, ctx_type)) {   // err.is(QueryError) is its ErrorKind
            AstExpr *value = make_type_value(typer, ident->type, (Ast *)literal);
            if (!value->type) return NULL;
            literal->head.replacement = value;
            return value->type;
        }

        // Try and transform the constant identifier into a constant literal. A type alias (also a type parameter like T) has no value
        if ((ident->flags & IDENTIFIER_IS_CONSTANT) && !(ident->flags & IDENTIFIER_IS_TYPE_ALIAS)) {
            if (is_primitive_type(ident->type->kind)) {

                if (ident->value->head.kind != AST_LITERAL) {
                    report_error_ast(typer->parser, LABEL_ERROR, (Ast *)ident, "Compiler Error: Got a non literal when trying to transform constant identifier to a basic literal");
                    return NULL;
                }

                if (ident->type->kind == TYPE_INTEGER && ctx_type && ctx_type->kind == TYPE_FLOAT) {
                    AstLiteral *lit_value = (AstLiteral *) ident->value;

                    double float_value = (double) lit_value->as.value.integer;
    
                    literal->kind              = LITERAL_FLOAT;
                    literal->as.value.floating = float_value;
                    literal->head.type         = ctx_type;

                    return ctx_type;
                }
            }
        }

        if (ident->known_code) return check_code_part_value(typer, (AstExpr *)literal, ident->known_code, ident->known_from, ident->type);
        if (ident->known_bool || ident->known_string) {
            bool is_enum = ident->known_string && ident->type && ident->type->kind == TYPE_ENUM;   // op of op := b.op
            AstExpr *constant = is_enum ? tree_enum_value(typer, ident->known_string, (Ast *)literal)
                              : ident->known_string ? tree_string(typer, ident->known_string, (Ast *)literal) : tree_bool(typer, ident->known_bool == 2, (Ast *)literal);
            Type *type = check_expression(typer, constant, is_enum ? ident->type : NULL);
            if (!type) return NULL;
            literal->head.replacement = constant;
            return type;
        }
        if (ident->type && ident->type->kind == TYPE_CODE) {   // As a value, the *ast.Code of its code
            if (ident->code) return check_code_value(typer, literal, ident);
            report_error_ast(typer->parser, LABEL_ERROR, (Ast *)literal, "'%s' is code, which is only read where the function is called", ident->name);
            return NULL;
        }
        // Narrowed by a check of its kind, e.g t.kind == .struct. 'x = value' gives it a value of its own type
        if (typer->narrowings.count > 0 && !(typer->current_place && typer->plain_assignment_target)) {
            Type *narrowed = narrowed_type(typer, ident);
            if (narrowed) return narrowed;
        }
        return ident->type;
    }}

    XXX;
}

void push_enclosing_function(Typer *typer, AstFunctionDefn *func_defn) {
    da_append(&typer->enclosing_function_stack, func_defn);
    typer->enclosing_function = func_defn;

    da_append(&typer->current_file->flattened_function_defns, func_defn);
}

// @FutureMe @Beware: This keeping track of an enclosing function stack might need to be tested thougholy as we can jump
// to a completely different function unrelated to the current function stack f.x when typechecking a function call.
// In this case we should either remember the enclosing function stack in restore_typer_state to account for this.
void pop_enclosing_function(Typer *typer) {
    da_remove(&typer->enclosing_function_stack, -1);
    if (typer->enclosing_function_stack.count == 0) {
        typer->enclosing_function = NULL;
    } else {
        typer->enclosing_function = da_get_deref(typer->enclosing_function_stack, -1);
    }
}

void reserve_local_storage(AstFunctionDefn *func_defn, int size) {
    if (func_defn == NULL) return; // Outside a function, e.g a slice literal in a constant: it is static data instead
    func_defn->num_bytes_locals += size;

    // @Todo: We should reserve the same amount of local-storage the same way as the codegenerator 
    // uses the memory, otherwise we either use up too much memory (like we do now) or the temporary 
    // storage is getting misplaced because of untracked padding or small alignments
    func_defn->num_bytes_locals = align_value(func_defn->num_bytes_locals, 8);
}

void reserve_temporary_storage(AstFunctionDefn *func_defn, int size) {
    if (func_defn == NULL) return; // Outside a function, e.g a global variable 'a: any = ...', which is an error as it isn't constant
    func_defn->temp_ptr += size;
    
    if (func_defn->temp_ptr > func_defn->num_bytes_temporaries) {
        func_defn->num_bytes_temporaries = func_defn->temp_ptr;
    }
}

void reset_temporary_storage(AstFunctionDefn *func_defn) {
    if (func_defn == NULL) return;
    func_defn->temp_ptr = 0;
}

AstIdentifier *get_struct_member(AstStruct *struct_defn, char *name) {
    return find_identifier_in_scope(struct_defn->members, name);
}

AstIdentifier *get_struct_method(AstStruct *struct_defn, char *name) {
    return find_identifier_in_scope(struct_defn->methods, name);
}

bool is_arithmetic_operator(TokenType op) {
    if (op == '+') return true;
    if (op == '-') return true;
    if (op == '*') return true;
    if (op == '/') return true;
    if (op == '%') return true;
    return false;
}

bool is_comparison_operator(TokenType op) {
    if (op == '<')                 return true;
    if (op == '>')                 return true;
    if (op == TOKEN_GREATER_EQUAL) return true;
    if (op == TOKEN_LESS_EQUAL)    return true;
    if (op == TOKEN_DOUBLE_EQUAL)  return true;
    if (op == TOKEN_NOT_EQUAL)     return true;
    return false;
}

bool is_bitwise_operator(TokenType op) {
    if (op == '&') return true;
    if (op == '^') return true;
    if (op == '|') return true;
    if (op == TOKEN_BITWISE_SHIFT_LEFT)  return true;
    if (op == TOKEN_BITWISE_SHIFT_RIGHT) return true;
    return false;
}

bool is_boolean_operator(TokenType op) {
    if (op == TOKEN_LOGICAL_AND)   return true;
    if (op == TOKEN_LOGICAL_OR)    return true;
    if (op == '!')                 return true;
    return false;
}

bool is_literal_identifier(AstExpr *expr) {
    return expr && expr->head.kind == AST_LITERAL && ((AstLiteral *)expr)->kind == LITERAL_IDENTIFIER;
}

bool is_untyped_literal(AstExpr *expr) {
    bool is_literal = expr->head.kind == AST_LITERAL;
    return is_literal && is_untyped_type(expr->type);
}

bool is_untyped_type(Type *type) {
    if (type == NULL) return false;

    TypePrimitive *prim = (TypePrimitive *)type;

    if (type->kind == TYPE_INTEGER) {
        return prim->kind == PRIMITIVE_UNTYPED_INT;
    }

    if (type->kind == TYPE_INTEGER) {
        return prim->kind == PRIMITIVE_UNTYPED_INT;
    }

    return false;
}
// a?.b or a?.m(x), where a is an optional or a pointer. The access is checked on the value inside (an AST_OPTIONAL_VALUE), and the
// whole is an optional of its type, which is empty when a is. 'whole' is the member access, or the call of a?.m(x)
Type *check_optional_chain(Typer *typer, AstExpr *whole, AstMemberAccess *ma) {
    Parser *parser = typer->parser;

    Type *left_type = check_expression(typer, ma->left, NULL);
    if (!left_type) return NULL;

    bool through_pointer = left_type->kind == TYPE_POINTER;
    Type *value_type = NULL;
    if (is_optional_type(left_type)) {
        value_type = optional_inner_type(left_type);
    } else if (through_pointer && !is_null_type(left_type)) {
        value_type = left_type;
    } else {
        report_error_ast(parser, LABEL_ERROR, (Ast *)ma->left, "?. is for optionals and pointers, but this is a %s", text_bold(type_to_str(left_type)));
        report_error_ast(parser, LABEL_HINT, NULL, "Use . instead");
        return NULL;
    }

    AstOptionalValue *value = ast_allocate(parser, sizeof(AstOptionalValue));
    value->head.head        = ma->left->head;
    value->head.head.kind   = AST_OPTIONAL_VALUE;
    value->head.head.flags  = AST_FLAG_COMPILER_GENERATED | AST_FLAG_IS_TYPE_CHECKED;
    value->head.type        = value_type;
    value->head.replacement = NULL;

    // The same access, on the value inside
    AstMemberAccess *access = ast_allocate(parser, sizeof(AstMemberAccess));
    memcpy(access, ma, sizeof(AstMemberAccess));
    access->left              = (AstExpr *)value;
    access->flags            &= ~MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN;
    access->head.type         = NULL;
    access->head.replacement  = NULL;
    access->head.head.flags  &= ~AST_FLAG_IS_TYPE_CHECKED;

    AstExpr *inner = (AstExpr *)access;
    if (whole->head.kind == AST_FUNCTION_CALL) {
        AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
        memcpy(call, whole, sizeof(AstFunctionCall));
        call->expression        = (AstExpr *)access;
        call->head.type         = NULL;
        call->head.replacement  = NULL;
        call->head.head.flags  &= ~AST_FLAG_IS_TYPE_CHECKED;
        inner = (AstExpr *)call;
    }

    Type *inner_type = check_expression(typer, inner, NULL);
    if (!inner_type) return NULL;

    // A ?.b that is an optional itself stays one optional, e.g user?.nickname for a nickname: ?string. A call that gives nothing gives nothing
    Type *result = inner_type;
    if (inner_type->kind != TYPE_VOID && !is_optional_type(inner_type)) {
        result = optional_type_of(typer, inner_type, (Ast *)whole);
        if (!result) return NULL;
    }

    AstOptionalChain *chain = ast_allocate(parser, sizeof(AstOptionalChain));
    chain->head.head        = whole->head;
    chain->head.head.kind   = AST_OPTIONAL_CHAIN;
    chain->head.head.flags  = AST_FLAG_COMPILER_GENERATED | AST_FLAG_IS_TYPE_CHECKED;
    chain->head.type        = result;
    chain->head.replacement = NULL;
    chain->left             = ma->left;
    chain->value            = value;
    chain->inner            = inner;
    chain->through_pointer  = !is_optional_type(left_type);

    whole->replacement = (AstExpr *)chain;
    whole->head.flags |= AST_FLAG_IS_TYPE_CHECKED;
    whole->type        = result;
    return result;
}
