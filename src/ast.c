#include "ast.h"

#define TABLE_IMPLEMENTATION
#define STRING_BUILDER_IMPLEMENTATION
#include "lib/table.h"
#include "lib/string_builder.h"


const char *ast_to_str(Ast *ast) {
    switch (ast->kind) {
    case AST_ERR:                return "AST_ERR";
    case AST_FILE:               return "AST_FILE";
    case AST_BLOCK:              return "AST_BLOCK";
    case AST_DECLARATION:        return "AST_DECLARATION";
    case AST_ASSIGNMENT:         return "AST_ASSIGNMENT";
    case AST_DIRECTIVE:          return "AST_DIRECTIVE";
    case AST_IMPORT:             return "AST_IMPORT";
    case AST_EXTERN:             return "AST_EXTERN";
    case AST_TYPEOF:             return "AST_TYPEOF";
    case AST_SIZEOF:             return "AST_SIZEOF";
    case AST_RUN:                return "AST_RUN";
    case AST_TYPE_VALUE:         return "AST_TYPE_VALUE";
    case AST_INSERT:             return "AST_INSERT";
    case AST_STRUCT:             return "AST_STRUCT";
    case AST_EXTEND:             return "AST_EXTEND";
    case AST_STRUCT_LITERAL:     return "AST_STRUCT_LITERAL";
    case AST_STRUCT_INITIALIZER: return "AST_STRUCT_INITIALIZER";
    case AST_ARRAY_LITERAL:      return "AST_ARRAY_LITERAL";
    case AST_ENUM:               return "AST_ENUM";
    case AST_ENUMERATOR:         return "AST_ENUMERATOR";
    case AST_ENUM_LITERAL:       return "AST_ENUM_LITERAL";
    case AST_FUNCTION_DEFN:      return "AST_FUNCTION_DEFN";
    case AST_FUNCTION_CALL:      return "AST_FUNCTION_CALL";
    case AST_OPTIONAL_CHAIN:     return "AST_OPTIONAL_CHAIN";
    case AST_OPTIONAL_VALUE:     return "AST_OPTIONAL_VALUE";
    case AST_ARGUMENT:           return "AST_ARGUMENT";
    case AST_IF:                 return "AST_IF";
    case AST_SWITCH:             return "AST_SWITCH";
    case AST_CASE:               return "AST_CASE";
    case AST_SWITCH_ARM:         return "AST_SWITCH_ARM";
    case AST_RETURN:             return "AST_RETURN";
    case AST_DEFER:              return "AST_DEFER";
    case AST_TRY:                return "AST_TRY";
    case AST_THROW:              return "AST_THROW";
    case AST_FOR:                return "AST_FOR";
    case AST_WHILE:              return "AST_WHILE";
    case AST_BREAK_OR_CONTINUE:  return "AST_BREAK_OR_CONTINUE";
    case AST_EXPR:               return "AST_EXPR";
    case AST_EXPR_STMT:          return "AST_EXPR_STMT";
    case AST_RANGE_EXPR:         return "AST_RANGE_EXPR";
    case AST_SEMICOLON_EXPR:     return "AST_SEMICOLON_EXPR";
    case AST_DEFAULT_VALUE:      return "AST_DEFAULT_VALUE";
    case AST_BINARY:             return "AST_BINARY";
    case AST_UNARY:              return "AST_UNARY";
    case AST_CAST:               return "AST_CAST";
    case AST_LITERAL:            return "AST_LITERAL";
    case AST_SUBSCRIPT:          return "AST_SUBSCRIPT";
    case AST_ACCESSOR:           return "AST_ACCESSOR";
    case AST_MEMBER_ACCESS:      return "AST_MEMBER_ACCESS";
    case AST_ARRAY_ACCESS:       return "AST_ARRAY_ACCESS";
    case AST_IDENTIFIER:         return "AST_IDENTIFIER";
    case AST_TYPE:               return "AST_TYPE";
    }

    return "UNKNOWN_AST";
    // printf("%s:%d: compiler-error: Could not give the name of AST node with type id %d\n", __FILE__, __LINE__, ast->kind);
    // exit(1);
}

// @Note - maybe make each of these into a global variable instead with prefix t_<TYPE>
TypePrimitive primitive_types[PRIMITIVE_COUNT] = {
    {.kind = PRIMITIVE_INVALID, .name = "invalid",   .head = {.kind = TYPE_INVALID, .size = 0}},
    {.kind = PRIMITIVE_UINT,    .name = "uint",      .head = {.kind = TYPE_INTEGER, .size = 4}},
    {.kind = PRIMITIVE_U8,      .name = "u8",        .head = {.kind = TYPE_INTEGER, .size = 1}},
    {.kind = PRIMITIVE_U16,     .name = "u16",       .head = {.kind = TYPE_INTEGER, .size = 2}},
    {.kind = PRIMITIVE_U32,     .name = "u32",       .head = {.kind = TYPE_INTEGER, .size = 4}},
    {.kind = PRIMITIVE_U64,     .name = "u64",       .head = {.kind = TYPE_INTEGER, .size = 8}},
    {.kind = PRIMITIVE_INT,     .name = "int",       .head = {.kind = TYPE_INTEGER, .size = 4}},
    {.kind = PRIMITIVE_I8,      .name = "i8",        .head = {.kind = TYPE_INTEGER, .size = 1}},
    {.kind = PRIMITIVE_I16,     .name = "i16",       .head = {.kind = TYPE_INTEGER, .size = 2}},
    {.kind = PRIMITIVE_I32,     .name = "i32",       .head = {.kind = TYPE_INTEGER, .size = 4}},
    {.kind = PRIMITIVE_I64,     .name = "i64",       .head = {.kind = TYPE_INTEGER, .size = 8}},
    {.kind = PRIMITIVE_FLOAT,   .name = "float",     .head = {.kind = TYPE_FLOAT,   .size = 4}},
    {.kind = PRIMITIVE_F32,     .name = "f32",       .head = {.kind = TYPE_FLOAT,   .size = 4}},
    {.kind = PRIMITIVE_F64,     .name = "f64",       .head = {.kind = TYPE_FLOAT,   .size = 8}},
    {.kind = PRIMITIVE_CHAR,    .name = "char",      .head = {.kind = TYPE_INTEGER, .size = 1}},
    {.kind = PRIMITIVE_BOOL,    .name = "bool",      .head = {.kind = TYPE_BOOL,    .size = 1}},
    {.kind = PRIMITIVE_VOID,    .name = "void",      .head = {.kind = TYPE_VOID,    .size = 0}},
    {.kind = PRIMITIVE_UNTYPED_INT,   .name = "number", .head = {.kind = TYPE_INTEGER, .size = 4}}, // Should probably match input - Alexander
    {.kind = PRIMITIVE_UNTYPED_FLOAT, .name = "untyped(float)", .head = {.kind = TYPE_FLOAT, .size = 4}},
};


Type *primitive_type(PrimitiveKind kind) {
    return (Type *)(&primitive_types[kind]);
}

const char *directive_names[] = {
    "invalid",
    "import",
    "extern"
};

TypePointer *type_defn_null_ptr = &(TypePointer){
    .head = {.kind = TYPE_POINTER, .size = 8},
    .pointer_to = (Type *)&(TypePrimitive){.kind = PRIMITIVE_VOID, .name = "void", .head = {.kind = TYPE_VOID, .size = 0}}
};

TypeString *type_defn_string = &(TypeString){
    .head = {.kind = TYPE_STRING, .size = 16},
    .struct_defn = NULL
};

TypeArray *type_defn_string_as_slice = &(TypeArray){
    .head = {
        .kind = TYPE_ARRAY, 
        .size = 16
    },
    .array_kind = ARRAY_SLICE,
    .elem_type = (Type *) &primitive_types[PRIMITIVE_CHAR],
    .struct_defn = NULL,
    .capacity_expr = NULL,
    .capacity = 0,
    .count = 0,
};

bool compare_user_types(const void *key, const void *item) {
    Type *ti = (*(Type **)(item));
    return strcmp((const char *)(key), ti->name) == 0;
}

TypeTable type_table_init(void) {
    TypeTable type_table  = {0};
    type_table.user_types = hash_table_init(32, sizeof(Type *), compare_user_types);
    type_table.types      = arena_init(sizeof(Type) * 128);
    return type_table;
}

Type *type_lookup(TypeTable *tt, char *name) {
    Type **found = hash_table_get(&tt->user_types, name);
    if (found != NULL) {
        return *found;
    }
    return NULL;
}

Type *type_add_user_defined(TypeTable *tt, Type *type) {
    Type *existing = (Type *)(hash_table_get(&tt->user_types, type->name));
    if (existing) {
        return existing;
    }

    hash_table_add(&tt->user_types, type->name, &type);
    return NULL;
}

void *type_alloc(TypeTable *tt, size_t size) {
    return arena_allocate(&tt->types, size);
}

bool  is_optional_type(Type *type);     // typer.c
Type *optional_inner_type(Type *type);

char *type_to_str(Type *type) {
    if (type->newtype) return type->newtype->name; // e.g Meters of 'Meters :: newtype f64;'
    switch (type->kind) {
    case TYPE_INVALID:
    case TYPE_VOID:
    case TYPE_BOOL:
    case TYPE_INTEGER:
    case TYPE_FLOAT: {
        TypePrimitive *prim = (TypePrimitive *)(type);
        return prim->name;
    }
    case TYPE_STRING: {
        return "string";
    }
    case TYPE_POINTER: {
        TypePointer *ptr = (TypePointer *)(type);
        StringBuilder sb = sb_init(32);
        sb_append(&sb, "*%s", type_to_str(ptr->pointer_to));

        return sb_to_string(&sb); // @Leak
    }
    case TYPE_ARRAY: {
        TypeArray *array = (TypeArray *)(type);
        StringBuilder sb = sb_init(32);

        switch (array->array_kind) {
        case ARRAY_FIXED: {
            sb_append(&sb, "[%d]%s", array->capacity, type_to_str(array->elem_type));
            break;
        }
        case ARRAY_SLICE: {
            sb_append(&sb, "[]%s", type_to_str(array->elem_type));
            break;
        }
        case ARRAY_DYNAMIC: {
            sb_append(&sb, "[..]%s", type_to_str(array->elem_type));
            break;
        }
        }

        return sb_to_string(&sb); // @Leak
    }
    case TYPE_NAME:      return type->name;
    case TYPE_CODE: {
        TypeCode *code = (TypeCode *)type;
        const char *name = code->node_name ? code->node_name : "Code";
        StringBuilder sb = sb_init(16);
        sb_append(&sb, "%s%s", code->node_name ? "ast." : "", name);   // e.g ast.FunctionCall
        if (code->of) sb_append(&sb, "<%s>", type_to_str(code->of));
        return sb.buffer;
    }
    case TYPE_FROM_VALUE: return ((TypeFromValue *)type)->resolved ? type_to_str(((TypeFromValue *)type)->resolved) : ((TypeFromValue *)type)->of ? "typeof(...)" : "eval ...";
    case TYPE_GENERIC_INSTANCE: {
        TypeGenericInstance *instance = (TypeGenericInstance *)(type);
        StringBuilder sb = sb_init(32);

        if (instance->is_standard && strcmp(type->name, "Optional") == 0 && instance->type_args.count == 1) {
            sb_append(&sb, "?%s", type_to_str(((Type **)instance->type_args.items)[0])); // ?int
            return sb_to_string(&sb);
        }

        sb_append(&sb, "%s<", type->name);
        for (int i = 0; i < instance->type_args.count; i++) {
            Type *arg = ((Type **)instance->type_args.items)[i];
            sb_append(&sb, "%s", type_to_str(arg));
            if (i + 1 < instance->type_args.count) {
                sb_append(&sb, ", ");
            }
        }
        sb_append(&sb, ">");

        return sb_to_string(&sb); // @Leak
    }
    case TYPE_STRUCT: {
        if (is_optional_type(type)) {
            StringBuilder sb = sb_init(32);
            sb_append(&sb, "?%s", type_to_str(optional_inner_type(type))); // ?int instead of Optional<int>
            return sb_to_string(&sb);
        }
        AstStruct *node = ((TypeStruct *)type)->node;
        if (node && node->generic_struct && node->generic_struct->identifier && node->type_args.count > 0) {
            // An instance e.g List<?int>, with the type arguments as they are written
            StringBuilder sb = sb_init(32);
            TypeStruct *generic = (TypeStruct *)node->generic_struct->identifier->type;
            const char *name = generic && generic->qualified_name ? generic->qualified_name : node->generic_struct->identifier->name;
            sb_append(&sb, "%s<", name);
            for (int i = 0; i < node->type_args.count; i++) {
                sb_append(&sb, "%s%s", i > 0 ? ", " : "", type_to_str(((Type **)node->type_args.items)[i]));
            }
            sb_append(&sb, ">");
            return sb_to_string(&sb);
        }
        return ((TypeStruct *)type)->qualified_name ? ((TypeStruct *)type)->qualified_name : type->name; // With the namespace e.g raylib.Color
    }
    case TYPE_ENUM:      return ((TypeEnum *)type)->qualified_name   ? ((TypeEnum *)type)->qualified_name   : type->name;
    case TYPE_FUNCTION: {
        TypeFunction *func = (TypeFunction *)(type);
        StringBuilder sb = sb_init(32);

        if (func->node->is_method) {
            sb_append(&sb, "method ");    
        }

        sb_append(&sb, "(");
        for (int i = 0; i < func->node->parameters.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)func->node->parameters.items)[i];
            sb_append(&sb, "%s", type_to_str(param->type));
            if (i + 1 < func->node->parameters.count) {
                sb_append(&sb, ", ");
            }
        }
        sb_append(&sb, ")");

        if (func->node->return_types.count == 1) {
            Type *return_type = ((Type **)func->node->return_types.items)[0];
            sb_append(&sb, " -> %s", type_to_str(return_type));
        } else {
            sb_append(&sb, " -> (");
            for (int i = 0; i < func->node->return_types.count; i++) {
                Type *return_type = ((Type **)func->node->return_types.items)[i];
                sb_append(&sb, "%s", type_to_str(return_type));
                if (i + 1 < func->node->return_types.count) {
                    sb_append(&sb, ", ");
                }
            }
            sb_append(&sb, ")");
        }
        return sb_to_string(&sb); // @Leak
    }
    case TYPE_TUPLE: {
        TypeTuple *tuple = (TypeTuple *)type;

        if (tuple->types.count == 1) {
            Type *t = ((Type **)tuple->types.items)[0];
            return type_to_str(t);
        }

        StringBuilder sb = sb_init(32);

        sb_append(&sb, "(");
        for (int i = 0; i < tuple->types.count; i++) {
            Type *t = ((Type **)tuple->types.items)[i];

            char *type_str = type_to_str(t);
            sb_append(&sb, "%s", type_str);
            
            if (i != tuple->types.count - 1) {
                sb_append(&sb, ", ");
            }

        }
        sb_append(&sb, ")");
        return sb_to_string(&sb); // @Leak
    }
    case TYPE_VARIADIC: {
        TypeVariadic *variadic = (TypeVariadic *)type;

        StringBuilder sb = sb_init(32);
        sb_append(&sb, "...");
        char *type_str = type_to_str(variadic->type);
        sb_append(&sb, "%s", type_str);
        
        return sb_to_string(&sb); // @Leak
    }
    case TYPE_ANY: {
        return "any";
    }
    }

    fprintf(stderr, "Internal Compiler Error: Unknown type kind: %d in type_to_str()", type->kind);
    exit(1);
}

bool is_primitive_type(TypeKind kind) {
    if (kind == TYPE_VOID)    return true;
    if (kind == TYPE_BOOL)    return true;
    if (kind == TYPE_INTEGER) return true;
    if (kind == TYPE_FLOAT)   return true;

    return false;
}

bool is_integral_type(Type *type) {
    if (type->kind == TYPE_INTEGER) return true;
    if (type->kind == TYPE_BOOL)    return true;
    if (type->kind == TYPE_ENUM)    return true;

    return false;
}

bool is_signed_integer(Type *type) {
    if (type->kind != TYPE_INTEGER) return false;

    TypePrimitive *prim = (TypePrimitive *)(type);
    switch (prim->kind) {
    case PRIMITIVE_UNTYPED_INT:
    case PRIMITIVE_INT:
    case PRIMITIVE_I8:
    case PRIMITIVE_I16:
    case PRIMITIVE_I32:
    case PRIMITIVE_I64:
        return true;
    default:
        return false;
    }
}

bool is_unsigned_integer(Type *type) {
    if (type->kind != TYPE_INTEGER) return false;

    TypePrimitive *prim = (TypePrimitive *)(type);
    switch (prim->kind) {
    case PRIMITIVE_CHAR:
    case PRIMITIVE_UINT:
    case PRIMITIVE_U8:
    case PRIMITIVE_U16:
    case PRIMITIVE_U32:
    case PRIMITIVE_U64:
        return true;
    default:
        return false;
    }
}

bool is_unsigned_integer_ish(Type *type) {
    if (type->kind == TYPE_BOOL) return true;   // treat as u8
    if (type->kind == TYPE_ENUM) {
        TypeEnum *type_enum = (TypeEnum *) type;
        return is_unsigned_integer(type_enum->backing_type);
    }

    return is_unsigned_integer(type);
}