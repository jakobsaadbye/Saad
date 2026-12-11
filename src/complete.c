//
// 'saad complete main.sd --at file:line:character' writes, as JSON, what can be written at a position: the names for
// completion, and the signature of the call the position is in, for signature help. See docs/lsp.md.
//
// The program is checked first. As the parser and the typer go on after errors, the code around the position is checked
// even when the line that is being written isn't whole. Then the text before the position says what is wanted:
//
//   * 'a.b.na'  the members of the value, type or namespace before the last '.', e.g fields and methods, the values of
//               an enum, the variants of a union or the declarations of a namespace
//   * 'na'      the names in scope at the position, and the keywords
//   * 'f(a, '   the signature of f, and which parameter is being written
//
// Included by compiler.c after index.c, whose kind_of(), detail_of() and doc_comment() it uses
//

#include <ctype.h>
#include <limits.h>

typedef struct Completion {
    bool  enabled;
    char *path;       // The file, as given
    int   line;       // From 0
    int   character;  // From 0, a byte of the line

    // The answer
    StringBuilder items;      // JSON objects, separated by commas
    int           item_count;
    char         *signature;  // A JSON object, or NULL
    char         *missing_import; // The namespace before the '.' isn't imported, e.g the fmt of 'fmt.pr'. Or NULL
} Completion;

Completion program_completion;

#define MAX_SEGMENTS 16

// A part of a chain like 'game.players[0].name()': a name, called or indexed
typedef struct Segment {
    char name[128];
    bool call;
    bool index;
    bool optional; // Reached with ?., so it is a member of the value inside an optional, e.g the b of a?.b
    int  array_start, array_end; // An array literal that the chain starts with, e.g the [1, 2] of [1, 2].map(f): its '[' and after its ']'
    int  start;    // Where its name starts in the text
} Segment;

// What a chain is: a namespace, a type by its name (e.g Shape. or Status.), or a value of a type
typedef struct Target {
    Namespace     *ns;
    AstIdentifier *type_name;
    Type          *primitive;   // A built-in type by its name, e.g the int of int.zero() or string.type
    Type          *type;
} Target;

// The built-in type of the name, e.g int or string, or NULL
static Type *primitive_named(Typer *typer, const char *name) {
    if (strcmp(name, "string") == 0) return typer->type_string ? (Type *)typer->type_string : NULL;
    for (int kind = PRIMITIVE_INVALID + 1; kind <= PRIMITIVE_VOID; kind++) {
        Type *type = primitive_type((PrimitiveKind)kind);
        if (type && type->kind != TYPE_VOID && strcmp(type_to_str(type), name) == 0) return type;
    }
    return NULL;
}

static bool is_name_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

// The offset of a line and a byte of it in the text
static int offset_of(const char *text, int line, int character) {
    int offset = 0;
    for (int l = 0; l < line && text[offset]; offset++) {
        if (text[offset] == '\n') l++;
    }
    for (int c = 0; c < character && text[offset] && text[offset] != '\n'; c++) offset++;
    return offset;
}

// The file of the program with the path
static AstFile *completion_file(DynamicArray files, const char *path) {
    char *absolute = get_absolute_path(path);
    for (int i = 0; i < files.count; i++) {
        AstFile *file = ((AstFile **)files.items)[i];
        if (absolute && same_path(file->absolute_path, absolute)) return file;
        if (same_path(file->absolute_path, path)) return file;
    }
    return NULL;
}

// The innermost block at the offset, or the scope of the file
static AstBlock *scope_at(AstFile *file, int offset) {
    AstBlock *best = file->scope;
    int best_size = INT_MAX;
    for (int i = 0; i < file->blocks.count; i++) {
        AstBlock *block = ((AstBlock **)file->blocks.items)[i];
        int start = block->head.start.input_idx;
        int end   = block->head.end.input_idx;
        if (end <= start || offset <= start || offset > end) continue;
        if (end - start < best_size) {
            best = block;
            best_size = end - start;
        }
    }
    return best;
}

// Reads a chain backwards from just before 'end', e.g 'a.b(1).c' of 'a.b(1).c.'. Returns the number of segments, or -1
static int read_chain(const char *text, int end, Segment *segments) {
    Segment reversed[MAX_SEGMENTS];
    int count = 0;
    int at = end;
    while (count < MAX_SEGMENTS) {
        Segment segment = {0};

        // Calls and indexes after the name, e.g the (1) of b(1)
        while (at > 0 && (text[at - 1] == ')' || text[at - 1] == ']')) {
            char close = text[at - 1];
            char open  = close == ')' ? '(' : '[';
            int depth = 0;
            int p = at - 1;
            for (; p >= 0; p--) {
                if (text[p] == close) depth++;
                if (text[p] == open && --depth == 0) break;
            }
            if (p < 0) return -1;

            // An array literal starts the chain, e.g [1, 2, 3].map(f): a '[...]' that isn't the index of something before it.
            // The brackets after it are its index, e.g the [0] of [1, 2][0]
            if (close == ']') {
                int before = p;
                while (before > 0 && (text[before - 1] == ' ' || text[before - 1] == '\t')) before--;
                char c = before > 0 ? text[before - 1] : 0;
                if (!is_name_char(c) && c != ')' && c != ']' && c != '"' && c != '\'' && c != '>') {
                    segment.array_start = p;
                    segment.array_end   = at;
                    strcpy(segment.name, "[]");
                    reversed[count++] = segment;
                    for (int i = 0; i < count; i++) segments[i] = reversed[count - 1 - i];
                    return count;
                }
            }
            if (close == ')') segment.call = true; else segment.index = true;
            at = p;
        }

        // The type arguments of an instance of a generic struct, e.g the <int> of List<int>.make. Its constants are those of the generic struct
        if (segment.call == false && segment.index == false && at > 0 && text[at - 1] == '>') {
            int depth = 0;
            int p = at - 1;
            for (; p >= 0; p--) {
                if (text[p] == '>') depth++;
                if (text[p] == '<' && --depth == 0) break;
                if (text[p] == ';' || text[p] == '{' || text[p] == '}' || text[p] == '\n') return -1;
            }
            if (p < 0) return -1;
            at = p;
        }

        int name_end = at;
        while (at > 0 && is_name_char(text[at - 1])) at--;
        int length = name_end - at;

        if (length == 0 || length >= (int)sizeof(segment.name) || isdigit((unsigned char)text[at])) return -1;
        memcpy(segment.name, &text[at], length);
        segment.start = at;
        reversed[count++] = segment;

        // Another part before it
        if (at > 2 && text[at - 1] == '.' && text[at - 2] == '?') {
            reversed[count - 1].optional = true; // a?.b
            at -= 2;
            continue;
        }
        if (at > 1 && text[at - 1] == '.' && text[at - 2] != '.') {
            at -= 1;
            continue;
        }
        break;
    }
    for (int i = 0; i < count; i++) segments[i] = reversed[count - 1 - i];
    return count;
}

// The type a value of the type has after a call or an index, e.g the return type of a function
static Type *after_call_or_index(Typer *typer, Type *type, Segment *segment) {
    if (type == NULL) return NULL;
    if (segment->call) {
        if (type->kind != TYPE_FUNCTION) return NULL;
        AstFunctionDefn *func = ((TypeFunction *)type)->node;
        if (func->return_types.count == 0) return NULL;
        type = ((Type **)func->return_types.items)[0];
    }
    if (segment->index) {
        if (type->kind == TYPE_POINTER) type = ((TypePointer *)type)->pointer_to;
        if (type->kind == TYPE_ARRAY) return ((TypeArray *)type)->elem_type;
        if (type->kind == TYPE_STRING) return primitive_type(PRIMITIVE_U8);
        if (type->kind == TYPE_STRUCT) {
            AstStruct *node = ((TypeStruct *)type)->node;
            AstIdentifier *index = get_struct_method(node, "index");
            if (index && index->type && index->type->kind == TYPE_FUNCTION) {
                Segment call = { .call = true };
                return after_call_or_index(typer, index->type, &call);
            }
            // An instance whose index() isn't made yet, e.g List<T>: its elements are where 'data' points
            AstIdentifier *data = get_struct_member(node, "data");
            if (data && data->type && data->type->kind == TYPE_POINTER) return ((TypePointer *)data->type)->pointer_to;
        }
        return NULL;
    }
    return type;
}

static Type *value_type_of(Type *type) {
    if (type && type->kind == TYPE_POINTER) return ((TypePointer *)type)->pointer_to;
    return type;
}

// The member of a value of the type, e.g a field or a method
int find_embedded_path(Typer *typer, TypeStruct *type, const char *name, AstIdentifier **path, Ast *site); // typer.c
DynamicArray *implemented_interfaces(Typer *typer, TypeStruct *holder, Type *self_type); // typer.c
bool implements_collection_interface(Typer *typer, TypeStruct *type, const char *name); // typer.c
const char *interface_giving(Typer *typer, const char *name); // typer.c

static AstIdentifier *member_of(Typer *typer, Type *type, const char *name) {
    type = value_type_of(type);
    if (type == NULL) return NULL;
    if (type->kind == TYPE_STRUCT) {
        AstStruct *node = ((TypeStruct *)type)->node;
        AstIdentifier *member = get_struct_member(node, (char *)name);
        if (!member) member = get_struct_method(node, (char *)name);
        // The methods of an instance are made when they are used, so one that isn't is a method of the generic struct
        if (!member && node->generic_struct) member = get_struct_method(node->generic_struct, (char *)name);
        if (member) return member;

        // One of an embedded member (@embed)
        AstIdentifier *path[8];
        int depth = find_embedded_path(typer, (TypeStruct *)type, name, path, NULL);
        if (depth > 0) {
            Type *inner = path[depth - 1]->type;
            if (inner->kind == TYPE_POINTER) inner = ((TypePointer *)inner)->pointer_to;
            return member_of(typer, inner, name);
        }
    }
    TypeStruct *holder = method_holder_of(typer, type);
    if (holder && holder->node) {
        AstIdentifier *member = get_struct_member(holder->node, (char *)name);
        if (!member) member = get_struct_method(holder->node, (char *)name);
        return member;
    }
    return NULL;
}

// The position completion is asked for, so names declared below it in a function are not seen
// The groups of a kind enum are values too where the kind is compared, e.g x.kind == .expr or case .expr (see expected_type_at)
static bool values_with_groups;

static AstFile *completing_file;

// The detail of a value of an enum, e.g "Num = 0", "= 2" or "Expr { num, add }" for a group
static char *value_detail(AstEnumerator *etor) {
    char *detail = enumerator_detail(etor);   // ": Num = 0", " = 2"
    return detail[0] == ':' ? detail + 2 : detail + 1;
}
static int      completing_offset;

// A name in scope at the position: in a function only the ones declared above it
static AstIdentifier *lookup_visible(AstBlock *scope, const char *name) {
    for (AstBlock *block = scope; block; block = block->parent) {
        bool is_file = completing_file && block == completing_file->scope;
        for (int i = 0; i < block->identifiers.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)block->identifiers.items)[i];
            if (strcmp(ident->name, name) != 0) continue;
            if (!is_file && ident->head.file == completing_file && ident->head.start.input_idx >= completing_offset) continue;
            return ident;
        }
        if (is_file) break;
    }
    return NULL;
}

// A private member of a struct of another namespace can't be used
static bool can_use(AstIdentifier *ident) {
    if (!(ident->flags & IDENTIFIER_IS_PRIVATE)) return true;
    AstFile *declared_in = ident->head.file;
    if (!declared_in || !completing_file) return true;
    if (declared_in == completing_file) return true;
    return declared_in->ns && declared_in->ns == completing_file->ns;
}

// What a declaration is when it is written, e.g a value of its type, or a type by its name
static bool target_of_identifier(Typer *typer, AstIdentifier *ident, Segment *segment, Target *target) {
    *target = (Target){0};
    if (ident->flags & IDENTIFIER_IS_NAMESPACE) {
        target->ns = ident->ns;
        return target->ns != NULL;
    }
    if (ident->flags & (IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_TYPE_ALIAS)) {
        if (segment->call || segment->index) return false;
        target->type_name = ident;
        return true;
    }
    // Narrowed there by a check of its kind, e.g the s of 's.' after 'if s.kind == .circle': the members of a *Circle
    Type *narrowed = completing_file ? narrowed_use_at(completing_file, segment->start) : NULL;
    target->type = after_call_or_index(typer, narrowed ? narrowed : ident->type, segment);
    return target->type != NULL;
}

// The type that a type name names, e.g the struct of 'Shape' or the type of an alias
static Type *named_type(AstIdentifier *name) {
    return name->type;
}

// In a method of a generic struct, which is only checked for its instances, self is a *List<T> that isn't a struct yet. It
// is the generic struct, so the editor gives its members, its methods and those on slices. The same for another type
// whose name isn't resolved yet
static Type *struct_of_unchecked_type(AstBlock *scope, Type *type) {
    bool pointer = type && type->kind == TYPE_POINTER;
    Type *value = pointer ? ((TypePointer *)type)->pointer_to : type;
    if (value == NULL || (value->kind != TYPE_NAME && value->kind != TYPE_GENERIC_INSTANCE) || value->name == NULL) return type;
    AstIdentifier *named = lookup_visible(scope, value->name);
    if (named == NULL || !(named->flags & IDENTIFIER_IS_NAME_OF_STRUCT) || named->type == NULL || named->type->kind != TYPE_STRUCT) return type;
    return named->type;   // A value or a pointer has the same members
}

// If the struct implements the interface of the prelude, e.g Iterable, through @implements. Of a generic struct that
// isn't an instance, e.g List<T> written in the text, its @implements is enough
static bool struct_implements(Typer *typer, TypeStruct *type, const char *name) {
    AstStruct *node = type->node;
    if (node->type_params.count > 0) return node->implements_token_index != 0;
    return implements_collection_interface(typer, type, name);
}

// The type of the elements of a slice, a fixed array or a collection (a struct with elements()), e.g the int of List<int>,
// for the methods on slices, which they all have. NULL for other types
static Type *element_type_of(Typer *typer, Type *type) {
    type = value_type_of(type);
    if (type == NULL) return NULL;
    if (type->kind == TYPE_ARRAY) return ((TypeArray *)type)->elem_type;
    if (type->kind != TYPE_STRUCT || is_optional_type(type)) return NULL;
    AstStruct *node = ((TypeStruct *)type)->node;
    if (!struct_implements(typer, (TypeStruct *)type, "Iterable")) return NULL;
    AstIdentifier *elements = get_struct_method(node, "elements");
    if (elements && elements->type && elements->type->kind == TYPE_FUNCTION) {
        Segment call = { .call = true };
        Type *slice = after_call_or_index(typer, elements->type, &call);
        if (slice && slice->kind == TYPE_ARRAY) return ((TypeArray *)slice)->elem_type;
    }
    // An instance whose elements() isn't made yet, e.g List<T>: its elements are where 'data' points
    AstIdentifier *data = get_struct_member(node, "data");
    if (data && data->type && data->type->kind == TYPE_POINTER) return ((TypePointer *)data->type)->pointer_to;
    return NULL;
}

// What the call of a method on slices gives, e.g the List<int> of xs.filter(f) of a []int. Its type parameters are the type
// of the elements: the one of the elements is, and another one, e.g the U of map, can't be known from the text, but it
// doesn't change the names that can follow, e.g the methods of the List that map gives
static Type *slice_method_result(Typer *typer, Type *receiver, Segment *segment) {
    if (!segment->call) return NULL;
    Type *element = element_type_of(typer, receiver);
    if (element == NULL) return NULL;
    AstFunctionDefn *method = find_slice_method(typer, segment->name);
    if (method == NULL || method->return_types.count == 0) return NULL;
    DynamicArray type_args = da_init(method->type_params.count > 0 ? method->type_params.count : 1, sizeof(Type *));
    for (int i = 0; i < method->type_params.count; i++) da_append(&type_args, element);
    AstFunctionDefn *instance = instantiate_generic_function(typer, method, type_args, (Ast *)method);
    if (instance == NULL || instance->return_types.count == 0) return NULL;
    Type *result = ((Type **)instance->return_types.items)[0];
    if (result == NULL || result->kind == TYPE_VOID || result->kind == TYPE_NAME) return NULL;
    Segment index_only = *segment;
    index_only.call = false;
    return after_call_or_index(typer, result, &index_only);
}

static Type *literal_type_before(Typer *typer, const char *text, int end);

// The type of an array literal from its '[' to after its ']', e.g a slice of int for [1, 2, 3], like the compiler gives
// it: the type of its elements, and float when one of the numbers is a float. NULL when an element isn't a literal
static Type *array_literal_type(Typer *typer, const char *text, int open, int end) {
    if (text == NULL || text[open] != '[') return NULL;
    Type *element = NULL;
    int depth = 0, start = open + 1;
    for (int p = open + 1; p < end; p++) {
        char c = text[p];
        if (c == '"') { for (p++; p < end && !(text[p] == '"' && text[p - 1] != '\\'); p++) {} continue; }
        if (c == '\'') { for (p++; p < end && text[p] != '\''; p++) { if (text[p] == '\\') p++; } continue; }
        if (c == '(' || c == '[' || c == '{') { depth++; continue; }
        if ((c == ')' || c == '}' || (c == ']' && depth > 0))) { depth--; continue; }
        if ((c == ',' && depth == 0) || (c == ']' && depth == 0)) {
            int e = p;
            while (e > start && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\n')) e--;
            if (e > start) {
                Type *one = literal_type_before(typer, text, e);
                if (one == NULL) return NULL;
                if (element == NULL || (element->kind == TYPE_INTEGER && one->kind == TYPE_FLOAT)) element = one;
            }
            start = p + 1;
            if (c == ']') break;
        }
    }
    if (element == NULL) return NULL;
    return (Type *)generate_slice_of(typer->parser, element);
}

// Follows the chain to what it is. 'skip_last' leaves out the last segment, e.g for the function of a call
static bool resolve_chain(Typer *typer, AstBlock *scope, Segment *segments, int count, Target *target) {
    typer->current_scope = scope;
    typer->parser->current_scope = scope;
    int next = 0;

    // An array literal, e.g [1, 2, 3] of [1, 2, 3].map(f)
    if (segments[0].array_end > segments[0].array_start) {
        Type *array = array_literal_type(typer, completing_file ? completing_file->text : NULL, segments[0].array_start, segments[0].array_end);
        if (array == NULL) return false;
        *target = (Target){ .type = after_call_or_index(typer, array, &segments[0]) }; // e.g [1, 2][0] is an int
        if (!target->type) return false;
        next = 1;
        goto rest;
    }

    // A built-in type, e.g int of int.zero() or int.type
    Type *primitive = segments[0].call || segments[0].index ? NULL : primitive_named(typer, segments[0].name);
    if (primitive) {
        *target = (Target){ .primitive = primitive };
        next = 1;
        goto rest;
    }

    // A namespace, which can have dots in its name, e.g game.physics
    AstIdentifier *first = lookup_visible(scope, segments[0].name);
    if (!first || (first->flags & IDENTIFIER_IS_NAMESPACE)) {
        char *names[MAX_SEGMENTS];
        int plain = 0;
        while (plain < count && !segments[plain].call && !segments[plain].index) {
            names[plain] = segments[plain].name;
            plain++;
        }
        for (int k = plain; k >= 1; k--) {
            Namespace *ns = namespace_of_names(typer, names, k);
            if (ns) {
                *target = (Target){ .ns = ns };
                next = k;
                break;
            }
        }
        if (next == 0) {
            if (!first) return false;
            if (!target_of_identifier(typer, first, &segments[0], target)) return false;
            next = 1;
        }
    } else {
        if (!target_of_identifier(typer, first, &segments[0], target)) return false;
        next = 1;
    }

rest:
    for (int i = next; i < count; i++) {
        Segment *segment = &segments[i];
        target->type = struct_of_unchecked_type(scope, target->type);
        if (target->ns) {
            AstIdentifier *ident = find_namespace_declaration(target->ns, segment->name);
            if (!ident || !target_of_identifier(typer, ident, segment, target)) return false;
            continue;
        }
        if (target->type_name || target->primitive) {
            Type *named = target->primitive ? target->primitive : named_type(target->type_name);
            if (named && strcmp(segment->name, "type") == 0 && !segment->call) {   // T.type, the descriptor of T
                *target = (Target){ .type = type_member_type(typer, named) };
                if (!target->type) return false;
                continue;
            }
            AstFunctionDefn *type_static = named && named->kind != TYPE_STRUCT ? find_type_static(typer, named, segment->name) : NULL;
            if (type_static) {   // e.g int.zero() of 'extend int { @static zero :: ... }'
                if (!target_of_identifier(typer, type_static->identifier, segment, target)) return false;
                continue;
            }
            if (target->primitive) return false;
        }
        if (target->type_name) {
            Type *type = named_type(target->type_name);
            if (type && type->kind == TYPE_STRUCT) {
                AstStruct *node = ((TypeStruct *)type)->node;
                AstIdentifier *member = node->static_members ? find_identifier_in_scope(node->static_members, segment->name) : NULL;
                if (!member && node->is_union && get_struct_member(node, segment->name)) {
                    *target = (Target){ .type = type }; // e.g Shape.empty is a Shape
                    continue;
                }
                if (!member) member = get_struct_method(node, segment->name);
                if (!member || !target_of_identifier(typer, member, segment, target)) return false;
                continue;
            }
            if (type && type->kind == TYPE_ENUM) {
                *target = (Target){ .type = type }; // e.g Status.open is a Status
                continue;
            }
            return false;
        }
        if (segment->optional && is_optional_type(target->type)) target->type = optional_inner_type(target->type);
        AstIdentifier *member = member_of(typer, target->type, segment->name);
        if (!member) {
            // A method on slices, e.g the filter of xs.filter(f).
            Type *result = slice_method_result(typer, target->type, segment);
            if (result) {
                target->type = result;
                continue;
            }
        }
        if (!member || !member->type) return false;
        target->type = after_call_or_index(typer, member->type, segment);
        if (!target->type) return false;
    }
    return true;
}

//
// The items
//

static void add_item_inserting(const char *name, const char *kind, const char *detail, const char *doc, const char *insert);

// More about the next item: the namespace it needs to be imported, and the number of parameters of a function or method,
// so an editor can write the parentheses of the call. A method is called on its receiver, which isn't counted
static const char *item_import     = NULL;
static int         item_parameters = -1;

static void add_item(const char *name, const char *kind, const char *detail, const char *doc) {
    add_item_inserting(name, kind, detail, doc, NULL);
}

// 'insert' is the text that is written instead of the name, e.g "radius: " for a field of a struct literal
static void add_item_inserting(const char *name, const char *kind, const char *detail, const char *doc, const char *insert) {
    StringBuilder *sb = &program_completion.items;
    if (program_completion.item_count > 0) sb_append(sb, ",");
    sb_append(sb, "\n  {\"label\": ");
    json_write_string(sb, name);
    sb_append(sb, ", \"kind\": ");
    json_write_string(sb, kind);
    sb_append(sb, ", \"detail\": ");
    json_write_string(sb, detail ? detail : "");
    if (doc && doc[0]) {
        sb_append(sb, ", \"doc\": ");
        json_write_string(sb, doc);
    }
    if (insert) {
        sb_append(sb, ", \"insert\": ");
        json_write_string(sb, insert);
    }
    if (item_import) {
        sb_append(sb, ", \"needsImport\": ");
        json_write_string(sb, item_import);
    }
    if (item_parameters >= 0) sb_append(sb, ", \"parameters\": %d", item_parameters);
    item_import     = NULL;
    item_parameters = -1;
    sb_append(sb, "}");
    program_completion.item_count++;
}

// A name the program has written itself, not one the compiler made, e.g '$tag'
static bool is_visible_name(const char *name) {
    return name && name[0] && name[0] != '$' && name[0] != '_';
}

// The functions the compiler builds the tree of a Code with (std/prelude/ast.sd), e.g astBinary. A program doesn't call
// them, so they aren't offered
static bool is_compiler_helper(Typer *typer, AstIdentifier *declared) {
    AstFile *ast_nodes = typer ? typer->parser->ast_file : NULL;
    if (!declared->type || declared->type->kind != TYPE_FUNCTION) return false;
    return ast_nodes && declared->head.file == ast_nodes;
}
static Typer *completing_typer;

// Written before the doc of the next item, e.g that a method of slices works on the elements of a collection
static const char *item_doc_prefix = NULL;

static void add_identifier(AstIdentifier *ident) {
    AstIdentifier *declared = ident->imported_from ? ident->imported_from : ident;
    if (!is_visible_name(ident->name) || (declared->flags & IDENTIFIER_IS_POISONED) || !can_use(declared)) return;
    if (is_compiler_helper(completing_typer, declared)) return;

    const char *kind = (declared->flags & IDENTIFIER_IS_NAMESPACE) ? "namespace" : kind_of(declared);
    char *detail = (declared->flags & IDENTIFIER_IS_NAMESPACE) ? "namespace" : detail_of(declared, kind);
    char *doc = !declared->head.file ? NULL
              : is_member_kind(kind) ? member_doc_comment(declared->head.file, declared->head.start.line)
              : doc_comment(declared->head.file, declared->head.start.line);
    if (strcmp(kind, "function") == 0 || strcmp(kind, "method") == 0) {
        AstFunctionDefn *func = function_of(declared);
        if (func) item_parameters = func->parameters.count - (func->is_method && func->parameters.count > 0 ? 1 : 0);
    }
    if (item_doc_prefix) {
        StringBuilder sb = sb_init(128);
        sb_append(&sb, "%s", item_doc_prefix);
        if (doc && doc[0]) sb_append(&sb, "\n\n%s", doc);
        doc = sb_to_string(&sb);
        item_doc_prefix = NULL;
    }
    add_item(ident->name, kind, detail, doc);
}

static bool already_added(DynamicArray *names, const char *name) {
    for (int i = 0; i < names->count; i++) {
        if (strcmp(((char **)names->items)[i], name) == 0) return true;
    }
    da_append(names, name);
    return false;
}

static void add_scope_identifiers(AstBlock *block, DynamicArray *seen) {
    if (!block) return;
    for (int i = 0; i < block->identifiers.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)block->identifiers.items)[i];
        if (!already_added(seen, ident->name)) add_identifier(ident);
    }
}

// The members of a value of the type: fields and methods. A slice or an array has count, data and the methods on slices
// The members and methods of the embedded members of a struct (@embed), after its own
static void add_embedded_members(TypeStruct *type, DynamicArray *seen, int depth) {
    if (depth > 8) return;
    DynamicArray members = type->node->members->identifiers;
    for (int i = 0; i < members.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)members.items)[i];
        if (!(member->flags & IDENTIFIER_IS_EMBEDDED) || member->type == NULL) continue;
        Type *embedded = member->type->kind == TYPE_POINTER ? ((TypePointer *)member->type)->pointer_to : member->type;
        if (embedded->kind != TYPE_STRUCT) continue;
        AstStruct *node = ((TypeStruct *)embedded)->node;
        add_scope_identifiers(node->members, seen);
        add_scope_identifiers(node->methods, seen);
        if (node->generic_struct) add_scope_identifiers(node->generic_struct->methods, seen);
        add_embedded_members((TypeStruct *)embedded, seen, depth + 1);
    }
}

// The methods with a body of the interfaces that the type implements, e.g greet of Named, after its own: the doc says
// which interface gives it
static void add_given_methods(Typer *typer, TypeStruct *holder, Type *self_type, DynamicArray *seen) {
    if (holder->node->type_params.count > 0) return;
    DynamicArray *interfaces = implemented_interfaces(typer, holder, self_type);
    for (int i = 0; i < interfaces->count; i++) {
        TypeStruct *iface = ((TypeStruct **)interfaces->items)[i];
        AstStruct  *node  = iface->node->generic_struct ? iface->node->generic_struct : iface->node;
        for (int j = 0; j < node->inside_methods.count; j++) {
            AstDeclaration *decl = ((AstDeclaration **)node->inside_methods.items)[j];
            if (decl->values.count != 1) continue;
            AstExpr *value = ((AstExpr **)decl->values.items)[0];
            if (value->head.kind != AST_FUNCTION_DEFN || !((AstFunctionDefn *)value)->is_given_method) continue;
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[0];
            if (already_added(seen, ident->name)) continue;
            StringBuilder sb = sb_init(64);
            sb_append(&sb, "A method of %s, which %s implements", node->identifier->name, type_to_str(self_type));
            item_doc_prefix = sb_to_string(&sb);
            add_identifier(ident);
            item_doc_prefix = NULL;
        }
    }
}

static void add_members(Typer *typer, Type *type) {
    DynamicArray seen = da_init(32, sizeof(char *));
    type = value_type_of(type);
    if (type == NULL) return;

    if (type->kind == TYPE_STRUCT) {
        AstStruct *node = ((TypeStruct *)type)->node;
        // The variants of a union are read with a switch, and an optional is read with its methods, not its fields item and present
        if (node->is_union) {
            if (!already_added(&seen, "kind")) add_item("kind", "field", "the variant it holds", NULL);
        } else if (!is_optional_type(type)) {
            add_scope_identifiers(node->members, &seen);
        }
        add_scope_identifiers(node->methods, &seen);
        if (node->generic_struct) add_scope_identifiers(node->generic_struct->methods, &seen); // The ones that aren't made yet
        add_embedded_members((TypeStruct *)type, &seen, 0);

        // A collection, e.g a List, has the methods on slices too, e.g xs.filter(f), which work on its elements(). The doc
        // says so, as they aren't methods of the collection itself
        add_given_methods(typer, (TypeStruct *)type, type, &seen);
        if (element_type_of(typer, type)) {
            bool sequence = struct_implements(typer, (TypeStruct *)type, "Sequence");
            AstBlock *slice_methods = typer->slice_method_holder ? typer->slice_method_holder->node->methods : NULL;
            for (int i = 0; slice_methods && i < slice_methods->identifiers.count; i++) {
                AstIdentifier *ident = ((AstIdentifier **)slice_methods->identifiers.items)[i];
                if (already_added(&seen, ident->name)) continue;
                const char *owner = interface_giving(typer, ident->name);
                if (owner == NULL || (strcmp(owner, "Sequence") == 0 && !sequence)) continue;
                item_doc_prefix = strcmp(owner, "Sequence") == 0
                    ? "A method of Sequence, which the collection implements: it works on the slice its elements() gives"
                    : "A method of Iterable, which the collection implements: it works on the slice its elements() gives";
                add_identifier(ident);
                item_doc_prefix = NULL;
            }
        }
    }
    if (type->kind == TYPE_ARRAY) {
        if (!already_added(&seen, "count")) add_item("count", "field", "i64", "The number of elements");
        if (!already_added(&seen, "data")) add_item("data", "field", "pointer to the first element", NULL);
        if (typer->slice_method_holder) add_scope_identifiers(typer->slice_method_holder->node->methods, &seen);
    }
    if (type->kind == TYPE_ANY && ((TypeAny *)type)->struct_defn) {
        add_scope_identifiers(((TypeAny *)type)->struct_defn->node->members, &seen);   // data and type, of the struct Any
    }
    TypeStruct *holder = type->kind == TYPE_STRUCT ? NULL : method_holder_of(typer, type);
    if (holder && holder->node) {
        add_scope_identifiers(holder->node->members, &seen);
        add_scope_identifiers(holder->node->methods, &seen);
        add_given_methods(typer, holder, type, &seen);
    }
}

// What every type written by its name has: T.type, its descriptor, and the @static functions of the extend blocks of a
// type that isn't a struct, e.g int.zero()
static void add_type_members(Type *type, DynamicArray *seen) {
    Typer *typer = completing_typer;
    if (typer == NULL || type == NULL) return;
    Type *descriptor = type_member_type(typer, type);
    if (descriptor && !already_added(seen, "type")) add_item("type", "constant", type_to_str(descriptor), "The descriptor of the type, e.g User.type.members");
    if (type->kind == TYPE_STRUCT) return;
    DynamicArray *statics = &typer->parser->type_statics;
    for (int i = 0; i < statics->count; i++) {
        AstFunctionDefn *func = ((AstFunctionDefn **)statics->items)[i];
        if (find_type_static(typer, type, func->identifier->name) == func && !already_added(seen, func->identifier->name)) add_identifier(func->identifier);
    }
}

// The text with the type parameter E of 'extend enum E' written as the enum, e.g []Color of []E
static char *with_enum_name(const char *text, const char *name) {
    StringBuilder sb = sb_init(64);
    for (int i = 0; text[i]; i++) {
        bool word_start = i == 0 || !(isalnum((unsigned char)text[i - 1]) || text[i - 1] == '_');
        bool word_end   = !(isalnum((unsigned char)text[i + 1]) || text[i + 1] == '_');
        if (text[i] == 'E' && word_start && word_end) sb_append(&sb, "%s", name);
        else sb_append(&sb, "%c", text[i]);
    }
    return sb_to_string(&sb);
}

// Writing a type by its name, e.g the values of an enum, the variants of a union or the constants of a struct
static void add_static_members(AstIdentifier *type_name) {
    DynamicArray seen = da_init(32, sizeof(char *));
    Type *type = named_type(type_name);
    if (type == NULL) return;
    if (type->kind == TYPE_ENUM) {
        AstEnum *node = ((TypeEnum *)type)->node;
        for (int i = 0; i < node->enumerators.count; i++) {
            AstEnumerator *etor = ((AstEnumerator **)node->enumerators.items)[i];
            add_item(etor->name, "enumMember", value_detail(etor), NULL);
        }

        // What every enum has, the constants and @static functions of 'extend enum E' of std/prelude/any.sd, with E the enum,
        // e.g Color.names and Color.from(n)
        char *name = type_to_str(type);
        DynamicArray *statics = &completing_typer->parser->enum_statics;
        for (int i = 0; i < statics->count; i++) {
            AstFunctionDefn *func = ((AstFunctionDefn **)statics->items)[i];
            if (find_enum_member(node, func->identifier->name) || already_added(&seen, func->identifier->name)) continue;
            Type *result = func->return_types.count > 0 ? ((Type **)func->return_types.items)[0] : NULL;
            if (func->is_enum_constant) {
                // Its type is that of its expression for this enum, e.g []Color of values
                DynamicArray type_args = da_init(1, sizeof(Type *));
                da_append(&type_args, type);
                AstFunctionDefn *instance = instantiate_generic_function(completing_typer, func, type_args, (Ast *)func);
                result = instance && instance->return_types.count > 0 ? ((Type **)instance->return_types.items)[0] : NULL;
                if (result && is_untyped_type(result)) result = primitive_type(PRIMITIVE_INT);
            }
            StringBuilder sb = sb_init(64);
            if (func->parameters.count > 0) {
                sb_append(&sb, "(");
                for (int j = 0; j < func->parameters.count; j++) {
                    AstIdentifier *param = ((AstIdentifier **)func->parameters.items)[j];
                    sb_append(&sb, "%s%s: %s", j ? ", " : "", param->name, param->type ? type_to_str(param->type) : "?");
                }
                sb_append(&sb, ") -> ");
            }
            sb_append(&sb, "%s", result ? type_to_str(result) : "void");
            char *detail = with_enum_name(sb_to_string(&sb), name);
            char *doc = func->identifier->head.file ? doc_comment(func->identifier->head.file, func->identifier->head.start.line) : NULL;
            if (func->parameters.count > 0) item_parameters = func->parameters.count;
            add_item(func->identifier->name, func->parameters.count > 0 ? "function" : "constant", detail, doc);
        }
    }
    if (type->kind == TYPE_STRUCT) {
        AstStruct *node = ((TypeStruct *)type)->node;
        if (node->is_union) {
            for (int i = 0; i < node->members->identifiers.count; i++) {
                AstIdentifier *variant = ((AstIdentifier **)node->members->identifiers.items)[i];
                if (is_visible_name(variant->name) && !already_added(&seen, variant->name)) add_item(variant->name, "variant", variant->type ? type_to_str(variant->type) : "", NULL);
            }
        }
        if (node->static_members) add_scope_identifiers(node->static_members, &seen);
    }
    add_type_members(type, &seen); // After the values, which are what you want most often
}

// The public declarations of a namespace, and the private ones for a file of the same namespace
static void add_namespace_declarations(Namespace *ns, AstFile *from) {
    DynamicArray seen = da_init(64, sizeof(char *));
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *file = ((AstFile **)ns->files.items)[i];
        for (int j = 0; j < file->scope->identifiers.count; j++) {
            AstIdentifier *ident = ((AstIdentifier **)file->scope->identifiers.items)[j];
            if (!is_declared_by(ident, file)) continue;
            if ((ident->flags & IDENTIFIER_IS_PRIVATE) && from->ns != ns) continue;
            if (!already_added(&seen, ident->name)) add_identifier(ident);
        }
    }
}

//
// Attributes, e.g '@pri|' over a declaration or '@json.|'. The attributes of the language, and the structs marked with @attribute
//

static bool is_attribute_struct(AstIdentifier *ident) {
    AstIdentifier *declared = ident->imported_from ? ident->imported_from : ident;
    if (!(declared->flags & IDENTIFIER_IS_NAME_OF_STRUCT) || !declared->type || declared->type->kind != TYPE_STRUCT) return false;
    AstStruct *node = ((TypeStruct *)declared->type)->node;
    return node && node->is_attribute;
}

static bool namespace_has_attributes(Namespace *ns, AstFile *from) {
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *file = ((AstFile **)ns->files.items)[i];
        for (int j = 0; j < file->scope->identifiers.count; j++) {
            AstIdentifier *ident = ((AstIdentifier **)file->scope->identifiers.items)[j];
            if (!is_declared_by(ident, file) || ((ident->flags & IDENTIFIER_IS_PRIVATE) && from->ns != ns)) continue;
            if (is_attribute_struct(ident)) return true;
        }
    }
    return false;
}

// The attribute structs of a namespace, after '@json.'
static void add_namespace_attributes(Namespace *ns, AstFile *from) {
    DynamicArray seen = da_init(16, sizeof(char *));
    for (int i = 0; i < ns->files.count; i++) {
        AstFile *file = ((AstFile **)ns->files.items)[i];
        for (int j = 0; j < file->scope->identifiers.count; j++) {
            AstIdentifier *ident = ((AstIdentifier **)file->scope->identifiers.items)[j];
            if (!is_declared_by(ident, file) || ((ident->flags & IDENTIFIER_IS_PRIVATE) && from->ns != ns)) continue;
            if (is_attribute_struct(ident) && !already_added(&seen, ident->name)) add_identifier(ident);
        }
    }
}

// After '@': the attributes of the language that the place takes, the attribute structs in scope, and the namespaces that have some
// True if the offset is directly in the body of a struct or union, e.g over a member. Read from the text, as the attribute
// that is being written can keep the struct from being parsed
static bool in_struct_body(const char *text, int offset) {
    int depth = 0;
    for (int p = offset - 1; p >= 0; p--) {
        if (text[p] == '}') depth++;
        if (text[p] != '{') continue;
        if (depth-- > 0) continue;
        int line = p;
        while (line > 0 && text[line - 1] != '\n') line--;
        for (int q = line; q + 6 <= p; q++) {
            if (strncmp(&text[q], "struct", 6) == 0 || strncmp(&text[q], "union", 5) == 0) return true;
        }
        return false;
    }
    return false;
}

static void add_attributes(AstFile *file, AstBlock *scope, int offset) {
    bool in_struct = in_struct_body(file->text, offset);
    if (in_struct) {
        add_item("embed", "keyword", "@embed: the members and methods of the member are reached as the struct's own", NULL);
    } else {
        add_item("private", "keyword", "@private: only the namespace (or the file) can use it", NULL);
        add_item_inserting("deprecated", "keyword", "@deprecated(\"message\"): a warning where it is used", NULL, "deprecated(\"\")");
        add_item("attribute", "keyword", "@attribute: the struct's values can be given as attributes", NULL);
        add_item("threadLocal", "keyword", "@threadLocal: each thread has its own global variable", NULL);
    }

    DynamicArray seen = da_init(32, sizeof(char *));
    for (AstBlock *block = scope; block; block = block->parent) {
        for (int i = 0; i < block->identifiers.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)block->identifiers.items)[i];
            if (already_added(&seen, ident->name)) continue;
            if (is_attribute_struct(ident)) add_identifier(ident);
            else if ((ident->flags & IDENTIFIER_IS_NAMESPACE) && ident->ns && namespace_has_attributes(ident->ns, file)) add_identifier(ident);
        }
        if (block == file->scope) break;
    }
}

static const char *keywords[] = {
    "if", "else", "for", "while", "in", "switch", "case", "return", "defer", "try", "catch", "throw", "break", "continue", "struct", "union", "interface", "extend", "enum", "enumflags", "newtype", "eval", "then", "insertcode", "default", "operator",
    "method", "import", "use", "namespace", "extern", "as", "new", "typeof", "sizeof", "true", "false", "null",
    "int", "uint", "float", "bool", "string", "any", "void", "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "f32", "f64",
};

// The names in scope at the position: locals declared above it, parameters, the file's declarations and imports
static void add_names_in_scope(AstFile *file, AstBlock *scope, int offset) {
    DynamicArray seen = da_init(128, sizeof(char *));
    for (AstBlock *block = scope; block; block = block->parent) {
        bool is_file = block == file->scope;
        for (int i = 0; i < block->identifiers.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)block->identifiers.items)[i];
            // In a function, only what is declared above. A parameter is declared before its body
            if (!is_file && ident->head.file == file && ident->head.start.input_idx >= offset) continue;
            if (!already_added(&seen, ident->name)) add_identifier(ident);
        }
        if (is_file) break;
    }
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
        if (!already_added(&seen, keywords[i])) add_item(keywords[i], "keyword", "", NULL);
    }

    // The namespaces of the standard library that the file doesn't import, e.g fmt. Choosing one imports it
    Parser *parser = completing_typer ? completing_typer->parser : NULL;
    for (int i = 0; parser && i < parser->namespaces.count; i++) {
        Namespace *ns = ((Namespace **)parser->namespaces.items)[i];
        if (!ns->is_standard || strchr(ns->name, '.') || ns == file->ns || ns->paths.count == 0) continue;
        if (already_added(&seen, ns->name)) continue;
        char detail[160];
        snprintf(detail, sizeof(detail), "import %s", ns->name);
        item_import = ns->name;
        add_item(ns->name, "namespace", detail, NULL);
    }
}

//
// Signature help
//

// If the closing quote at p ends a character literal, e.g 'a' or '\n', where it starts. Otherwise p
static int start_of_character(const char *text, int p) {
    if (text[p] != '\'') return p;
    if (p >= 2 && text[p - 2] == '\'' && text[p - 1] != '\\') return p - 2;                      // 'a'
    if (p >= 3 && text[p - 3] == '\'' && text[p - 2] == '\\') return p - 3;                       // '\n'
    if (p >= 5 && text[p - 5] == '\'' && text[p - 4] == '\\' && text[p - 3] == 'x') return p - 5;  // '\x41'
    return p;
}

// The '(' of the call the offset is in, and which argument it is at. -1 if it isn't in one
// Where the string that the offset is in starts, its '"', or -1 when the offset isn't in a string of its line. While a
// string is being written, e.g 'print("% is |', the call is found from before it
static int start_of_string_at(const char *text, int offset) {
    int line = offset;
    while (line > 0 && text[line - 1] != '\n') line--;
    int open = -1;
    for (int p = line; p < offset; p++) {
        if (open < 0 && text[p] == '/' && text[p + 1] == '/') return -1; // A comment
        if (open < 0 && text[p] == '\'') {                                // A character, e.g '"'
            p++;
            if (p < offset && text[p] == '\\') p++;
            while (p < offset && text[p] != '\'') p++;
            continue;
        }
        if (text[p] == '\\' && open >= 0) { p++; continue; }
        if (text[p] == '"') open = open < 0 ? p : -1;
    }
    return open;
}

// If the '{' or '[' at p starts a literal, e.g 'Point{' or '[1, 2' of an argument, and not a block, e.g 'if x {', '() {' or '=> {'
static bool starts_literal(const char *text, int p) {
    if (text[p] == '[') return true;
    int q = p;
    while (q > 0 && (text[q - 1] == ' ' || text[q - 1] == '\t')) q--;
    if (q == 0) return false;
    char before = text[q - 1];
    if (before == ')' || before == '\n' || before == ';' || before == '{' || before == '}') return false; // A body, e.g of a function
    if (before == '>' && q > 1 && text[q - 2] == '=') return false;                                         // The body of a lambda
    if (before == '(' || before == ',' || before == ':' || before == '=' || before == '>') return true;      // e.g f({1, 2}), Pair<int>{
    if (!is_name_char(before)) return false;
    // A name: a struct literal, e.g Point{, unless it is the condition of a statement, e.g 'if ok {' or 'for x in xs {'
    int line = q - 1;
    while (line > 0 && text[line - 1] != '\n') line--;
    while (text[line] == ' ' || text[line] == '\t') line++;
    const char *keywords[] = {"if ", "else", "for ", "while ", "switch ", "case ", "defer", "try", "catch"};
    for (int k = 0; k < (int)(sizeof(keywords) / sizeof(keywords[0])); k++) {
        if (strncmp(&text[line], keywords[k], strlen(keywords[k])) == 0) return false;
    }
    return true;
}

static int argument_start = -1; // Where the argument at the offset starts: after the '(' or the ',' before it

static int open_paren_of_call(const char *text, int offset, int *argument) {
    int depth = 0;
    *argument = 0;
    argument_start = -1;
    int in_string = start_of_string_at(text, offset);
    if (in_string >= 0) offset = in_string;
    for (int p = offset - 1; p >= 0; p--) {
        p = start_of_character(text, p);
        if (text[p] == '\'') continue;
        char c = text[p];
        if (c == '"') {  // Skips a string backwards
            for (p--; p >= 0 && !(text[p] == '"' && (p == 0 || text[p - 1] != '\\')); p--) {}
            continue;
        }
        if (c == ')' || c == ']' || c == '}') depth++;
        else if (c == '[' || c == '{') {
            if (depth == 0) {
                // In a literal that is an argument, e.g 'f(1, Point{2, |': the argument is the literal, whose commas are its own
                if (!starts_literal(text, p)) return -1; // e.g in a block, not a call
                *argument = 0;
                argument_start = -1;
                continue;
            }
            depth--;
        }
        else if (c == '(') {
            if (depth == 0) {
                if (argument_start < 0) argument_start = p + 1;
                return p;
            }
            depth--;
        }
        else if (c == ',' && depth == 0) {
            if (argument_start < 0) argument_start = p + 1;
            (*argument)++;
        }
        else if (c == ';' && depth == 0) return -1;
    }
    return -1;
}

// 'by_name' when the argument names its parameter, e.g newline: of print, which is then the parameter, also after a variadic one
static void write_signature(AstIdentifier *ident, AstFunctionDefn *func, bool skip_receiver, int argument, bool by_name) {
    StringBuilder label  = sb_init(128);
    StringBuilder params = sb_init(128);
    sb_append(&label, "%s(", ident->name);
    sb_append(&params, "[");

    int first = (skip_receiver && func->is_method) ? 1 : 0;
    int shown = 0;
    for (int i = first; i < func->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func->parameters.items)[i];
        StringBuilder one = sb_init(64);
        sb_append(&one, "%s", parameter_text(param));
        if (shown > 0) {
            sb_append(&label, ", ");
            sb_append(&params, ", ");
        }
        sb_append(&label, "%s", one.buffer);
        json_write_string(&params, one.buffer);
        shown++;
    }
    sb_append(&label, ")");
    for (int i = 0; i < func->return_types.count; i++) {
        Type *type = ((Type **)func->return_types.items)[i];
        if (type->kind == TYPE_VOID) continue;
        sb_append(&label, i == 0 ? " -> %s" : ", %s", type_to_str(type));
    }
    sb_append(&params, "]");

    // A variadic parameter takes the rest of the arguments
    int active = argument;
    for (int i = first; i < func->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func->parameters.items)[i];
        if (!by_name && param->type && param->type->kind == TYPE_VARIADIC && active > i - first) active = i - first;
    }
    if (shown > 0 && active >= shown) active = shown - 1;

    AstIdentifier *declared = ident->imported_from ? ident->imported_from : ident;
    char *doc = declared->head.file ? doc_comment(declared->head.file, declared->head.start.line) : NULL;

    StringBuilder sb = sb_init(256);
    sb_append(&sb, "{\"label\": ");
    json_write_string(&sb, label.buffer);
    sb_append(&sb, ", \"parameters\": %s, \"active\": %d", params.buffer, active);
    if (doc && doc[0]) {
        sb_append(&sb, ", \"doc\": ");
        json_write_string(&sb, doc);
    }
    sb_append(&sb, "}");
    program_completion.signature = sb.buffer;
}

// The call the offset is in: its function, and the argument at the offset. 'on_value' is set for a method called on a
// value, whose receiver isn't an argument
typedef struct Call {
    AstIdentifier   *ident;
    AstFunctionDefn *func;
    bool             on_value;
    int              argument;
    char             named[64]; // The name of a named argument at the position, e.g 'by' of 'grow(by: |', or empty
} Call;

static bool call_at(Typer *typer, AstFile *file, AstBlock *scope, int offset, Call *call) {
    *call = (Call){0};
    int open = open_paren_of_call(file->text, offset, &call->argument);
    if (open < 0) return false;

    // A named argument, e.g 'newline: |' of print("x", newline: true), is for the parameter with its name
    call->named[0] = 0;
    if (argument_start >= 0) {
        int p = argument_start;
        while (p < offset && (file->text[p] == ' ' || file->text[p] == '\t' || file->text[p] == '\n')) p++;
        int name = p;
        while (p < offset && is_name_char(file->text[p])) p++;
        int length = p - name;
        while (p < offset && file->text[p] == ' ') p++;
        if (length > 0 && length < (int)sizeof(call->named) && p < offset && file->text[p] == ':' && file->text[p + 1] != ':') {
            memcpy(call->named, &file->text[name], length);
            call->named[length] = 0;
        }
    }

    int end = open;
    while (end > 0 && (file->text[end - 1] == ' ' || file->text[end - 1] == '\t')) end--;
    Segment segments[MAX_SEGMENTS];
    int count = read_chain(file->text, end, segments);
    if (count <= 0) return false;

    // The function is the last part. The parts before it are what it is called on
    AstBlock *call_scope = scope_at(file, open);
    if (call_scope) scope = call_scope;
    AstIdentifier *function = NULL;
    if (count == 1) {
        function = lookup_visible(scope, segments[0].name);
    } else {
        Target target;
        if (!resolve_chain(typer, scope, segments, count - 1, &target)) return false;
        const char *name = segments[count - 1].name;
        if (target.ns) function = find_namespace_declaration(target.ns, (char *)name);
        else if (target.type_name && named_type(target.type_name) && named_type(target.type_name)->kind == TYPE_STRUCT) {
            function = get_struct_method(((TypeStruct *)named_type(target.type_name))->node, (char *)name);
        }
        else if (target.type) {
            function = member_of(typer, target.type, name);
            call->on_value = true;
            // A method on slices is a function, and the slice is its first argument
            if (!function && value_type_of(target.type)->kind == TYPE_ARRAY) {
                AstFunctionDefn *method = find_slice_method(typer, name);
                if (method) {
                    call->ident = method->identifier;
                    call->func  = method;
                    return true;
                }
            }
        }
    }
    if (!function || !function->type || function->type->kind != TYPE_FUNCTION) return false;
    call->ident = function;
    call->func  = ((TypeFunction *)function->type)->node;
    return true;
}

static void complete_signature(Typer *typer, AstFile *file, AstBlock *scope, int offset) {
    Call call;
    if (!call_at(typer, file, scope, offset, &call)) return;
    int argument = call.argument;
    bool by_name = false;
    if (call.named[0]) {
        int first = (call.on_value && call.func->is_method) ? 1 : 0;
        for (int i = first; i < call.func->parameters.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)call.func->parameters.items)[i];
            if (strcmp(param->name, call.named) == 0) { argument = i - first; by_name = true; }
        }
    }
    write_signature(call.ident, call.func, call.on_value, argument, by_name);
}

// The type of the parameter that the argument at the offset is given to, or NULL
static Type *parameter_type_at(Typer *typer, AstFile *file, AstBlock *scope, int offset) {
    Call call;
    if (!call_at(typer, file, scope, offset, &call)) return NULL;
    int index = call.argument + ((call.on_value && call.func->is_method) ? 1 : 0);
    if (index >= call.func->parameters.count) index = call.func->parameters.count - 1; // A variadic parameter
    if (index < 0) return NULL;
    AstIdentifier *param = ((AstIdentifier **)call.func->parameters.items)[index];
    return param->type;
}

//
// Struct literals, e.g 'Point{x: 1, |}': the fields that aren't written yet, and the type of the field a value is for
//

typedef struct Literal {
    AstStruct *node;       // The struct of the literal
    int        open;       // Its '{'
    char       field[128]; // The field whose value is at the offset, e.g 'x' of 'Point{x: |'. Empty when a name is written
    bool       in_value;   // After 'name:', so a value is written, not the name of a field
} Literal;

static void skip_spaces_back(const char *text, int *at) {
    while (*at > 0 && isspace((unsigned char)text[*at - 1])) (*at)--;
}

// If the '(' at open starts the value of an attribute, e.g the ( of '@cli.Arg(' or '@json.Field('
static bool is_attribute_open(const char *text, int open) {
    int p = open;
    while (p > 0 && isspace((unsigned char)text[p - 1])) p--;
    int end = p;
    while (p > 0 && (is_name_char(text[p - 1]) || text[p - 1] == '.')) p--;
    return p < end && p > 0 && text[p - 1] == '@';
}

// The struct literal the offset is directly in, not in a call or an array of it
static bool literal_at(Typer *typer, AstFile *file, int offset, Literal *literal) {
    const char *text = file->text;
    *literal = (Literal){0};
    int depth = 0;
    int element = -1; // The start of the element at the offset: after its ',' or the '{'
    int open = -1;
    for (int p = offset - 1; p >= 0; p--) {
        p = start_of_character(text, p);
        if (text[p] == '\'') continue;
        char c = text[p];
        if (c == '"') {
            for (p--; p >= 0 && !(text[p] == '"' && (p == 0 || text[p - 1] != '\\')); p--) {}
            continue;
        }
        if (c == ')' || c == ']' || c == '}') depth++;
        else if (c == '(' || c == '[') {
            if (depth == 0) {
                // The value of an attribute is a struct literal in ( ), e.g '@cli.Arg(help: "x", |'
                if (c == '(' && is_attribute_open(text, p)) { open = p; break; }
                return false;
            }
            depth--;
        }
        else if (c == '{') {
            if (depth == 0) { open = p; break; }
            depth--;
        }
        else if (c == ',' && depth == 0 && element < 0) element = p + 1;
        else if (c == ';' && depth == 0) return false;
    }
    if (open < 0) return false;
    if (element < 0) element = open + 1;

    // The type before the '{', e.g Point, geometry.Vec2 or Pair<int>
    int end = open;
    skip_spaces_back(text, &end);

    // No type: it comes from where the literal is written, e.g '[{...}, {|' for a []Person
    bool has_type_name = end > 0 && (is_name_char(text[end - 1]) || text[end - 1] == '>');
    if (!has_type_name || (end >= 2 && text[end - 1] == '>' && text[end - 2] == '=')) {
        for (int i = 0; i < inferred_literals.count; i++) {
            InferredLiteral *inferred = &((InferredLiteral *)inferred_literals.items)[i];
            if (inferred->file == file && inferred->open == open) {
                literal->node = inferred->node;
                break;
            }
        }
        if (!literal->node) return false;
        literal->open = open;
        goto names;
    }

    if (end > 0 && text[end - 1] == '>') {
        int angle = 0;
        for (end--; end >= 0; end--) {
            if (text[end] == '>') angle++;
            if (text[end] == '<' && --angle == 0) break;
        }
        if (end < 0) return false;
    }
    Segment segments[MAX_SEGMENTS];
    int count = read_chain(text, end, segments);
    if (count <= 0) return false;
    Target target;
    if (!resolve_chain(typer, scope_at(file, open), segments, count, &target) || !target.type_name) return false;
    Type *type = named_type(target.type_name);
    if (!type || type->kind != TYPE_STRUCT) return false;
    literal->node = ((TypeStruct *)type)->node;
    literal->open = open;

names:;
    // 'name: value' or just a name
    int colon = -1;
    for (int p = element; p < offset; p++) {
        if (text[p] == ':' && text[p + 1] != ':' && text[p + 1] != '=') { colon = p; break; }
    }
    if (colon >= 0) {
        int name_end = colon;
        skip_spaces_back(text, &name_end);
        int name_start = name_end;
        while (name_start > element && is_name_char(text[name_start - 1])) name_start--;
        int length = name_end - name_start;
        if (length > 0 && length < (int)sizeof(literal->field)) memcpy(literal->field, &text[name_start], length);
        literal->in_value = true;
    } else {
        for (int p = element; p < offset; p++) {
            if (!isspace((unsigned char)text[p]) && !is_name_char(text[p])) return false; // e.g 'Vec2{1, 2 + |', which has no names
        }
    }
    return true;
}

// If the field is written in the literal already, e.g the 'x' of 'Point{x: 1, |'
static bool field_is_written(const char *text, int open, int offset, const char *name) {
    int length = strlen(name);
    int depth = 0;
    for (int p = open + 1; p + length < offset; p++) {
        char c = text[p];
        if (c == '(' || c == '[' || c == '{') depth++;
        if (c == ')' || c == ']' || c == '}') depth--;
        if (depth != 0 || strncmp(&text[p], name, length) != 0) continue;
        if (p > 0 && is_name_char(text[p - 1])) continue;
        int after = p + length;
        while (after < offset && isspace((unsigned char)text[after])) after++;
        if (text[after] == ':') return true;
    }
    return false;
}

static void add_literal_fields(Literal *literal, const char *text, int offset) {
    AstStruct *node = literal->node;
    for (int i = 0; i < node->members->identifiers.count; i++) {
        AstIdentifier *member = ((AstIdentifier **)node->members->identifiers.items)[i];
        if (!is_visible_name(member->name) || (member->flags & IDENTIFIER_IS_STRUCT_METHOD)) continue;
        if (member->type && member->type->kind == TYPE_FUNCTION) continue;
        if (field_is_written(text, literal->open, offset, member->name)) continue;
        char insert[160];
        snprintf(insert, sizeof(insert), "%s: ", member->name);
        AstFile *declared_in = member->head.file;
        char *doc = declared_in ? member_doc_comment(declared_in, member->head.start.line) : NULL;
        add_item_inserting(member->name, node->is_union ? "variant" : "field", member->type ? type_to_str(member->type) : "", doc, insert);
    }
}

//
// Named arguments, e.g 'fmt.print("hi", ne|' gives 'newline: '. The parameters of the call that aren't given by name yet
//

// True if the name that starts at 'start' starts an argument, e.g after the '(' or a ',' of a call, not after 'name:'
static bool starts_argument(const char *text, int start) {
    int p = start - 1;
    while (p >= 0 && isspace((unsigned char)text[p])) p--;
    return p >= 0 && (text[p] == '(' || text[p] == ',');
}

// The number of arguments before 'end' that are given by position, e.g 1 for 'area(2, label: "x", |'
static int positional_arguments(const char *text, int open, int end) {
    int count = 0;
    int depth = 0;
    bool at_start = true;
    for (int p = open + 1; p < end; p++) {
        char c = text[p];
        if (depth == 0 && at_start && !isspace((unsigned char)c) && c != ',') {
            // A named argument starts with 'name:'
            at_start = false;
            int q = p;
            while (q < end && is_name_char(text[q])) q++;
            while (q < end && isspace((unsigned char)text[q])) q++;
            bool named = q > p && q < end && text[q] == ':' && text[q + 1] != ':';
            if (!named) count++;
        }
        if (c == '"') { // Skips a string
            for (p++; p < end && !(text[p] == '"' && text[p - 1] != '\\'); p++) {}
            continue;
        }
        if (c == '(' || c == '[' || c == '{') depth++;
        if (c == ')' || c == ']' || c == '}') depth--;
        if (depth == 0 && c == ',') at_start = true;
    }
    return count;
}

static void add_parameter_names(Typer *typer, AstFile *file, AstBlock *scope, int start) {
    if (!starts_argument(file->text, start)) return;
    Call call;
    if (!call_at(typer, file, scope, start, &call)) return;
    int argument;
    int open = open_paren_of_call(file->text, start, &argument);
    if (open < 0) return;

    int first = (call.on_value && call.func->is_method) ? 1 : 0; // The receiver of a method called on a value isn't an argument
    int given = positional_arguments(file->text, open, start);  // The first parameters, up to a variadic one, which takes the rest
    for (int i = first; i < call.func->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)call.func->parameters.items)[i];
        if (param->type && param->type->kind == TYPE_VARIADIC) given = 0;
        if (i - first < given) continue;
        if (!is_visible_name(param->name) || (param->head.flags & AST_FLAG_COMPILER_GENERATED)) continue;
        if (strcmp(param->name, "self") == 0 && call.func->self_struct) continue;
        if (field_is_written(file->text, open, start, param->name)) continue;
        char insert[160];
        snprintf(insert, sizeof(insert), "%s: ", param->name);
        add_item_inserting(param->name, "parameter", parameter_text(param), NULL, insert);
    }
}

//
// A '.' with nothing before it, e.g 'status == .open'. Its type comes from where it is written
//

static bool ends_with_word(const char *text, int end, const char *word) {
    int length = strlen(word);
    if (end < length || strncmp(&text[end - length], word, length) != 0) return false;
    return end == length || !is_name_char(text[end - length - 1]);
}

// The value type of a chain that ends just before 'end', e.g the 'status' of 'status == '
static Type *type_of_chain_before(Typer *typer, AstFile *file, AstBlock *scope, int end) {
    skip_spaces_back(file->text, &end);
    Segment segments[MAX_SEGMENTS];
    int count = read_chain(file->text, end, segments);
    if (count <= 0) return NULL;
    Target target;
    if (!resolve_chain(typer, scope, segments, count, &target)) return NULL;
    if (target.type_name) return NULL;
    return target.type;
}

// The type that the '.' at 'dot' is a value of, or NULL
static Type *expected_type_at(Typer *typer, AstFile *file, AstBlock *scope, int dot) {
    const char *text = file->text;
    int at = dot;
    skip_spaces_back(text, &at);
    if (at == 0) return NULL;
    char c = text[at - 1];
    char before = at > 1 ? text[at - 2] : 0;

    // a == .open, a != .open
    if (c == '=' && (before == '=' || before == '!')) {
        values_with_groups = true;
        return type_of_chain_before(typer, file, scope, at - 2);
    }

    // a = .open, a: Status = .open, but not a := .open, which has no type to go by
    if (c == '=' && before != ':' && before != '<' && before != '>' && before != '=') {
        int end = at - 1;
        skip_spaces_back(text, &end);
        Segment segments[MAX_SEGMENTS];
        int count = read_chain(text, end, segments);
        if (count <= 0) return NULL;
        Target target;
        if (!resolve_chain(typer, scope, segments, count, &target)) return NULL;
        if (target.type_name) return named_type(target.type_name); // The type of a declaration, e.g 'Status' of 'a: Status ='
        return target.type;
    }

    // case .open, in the switch on a value of the type
    if (ends_with_word(text, at, "case")) {
        values_with_groups = true;
        int depth = 0;
        for (int p = at - 5; p >= 0; p--) {
            if (text[p] == '}') depth++;
            if (text[p] == '{' && depth-- == 0) {
                int end = p;
                skip_spaces_back(text, &end);
                return type_of_chain_before(typer, file, scope_at(file, p), end);
            }
        }
        return NULL;
    }

    // return .open
    if (ends_with_word(text, at, "return")) {
        AstFunctionDefn *func = scope ? scope->enclosing_function : NULL;
        if (!func || func->return_types.count == 0) return NULL;
        return ((Type **)func->return_types.items)[0];
    }

    // f(.open), f(a, .open)
    if (c == '(' || c == ',') {
        Literal literal;
        if (c == ',' && literal_at(typer, file, dot, &literal)) return NULL; // e.g 'Point{x: 1, .' isn't a value
        return parameter_type_at(typer, file, scope, dot);
    }

    // Point{kind: .open}
    if (c == ':') {
        Literal literal;
        if (!literal_at(typer, file, dot, &literal) || !literal.field[0]) return NULL;
        AstIdentifier *member = get_struct_member(literal.node, literal.field);
        return member ? member->type : NULL;
    }
    return NULL;
}

// The values that can be written as '.name' for the type: the values of an enum and the variants of a union
static void add_values_of(Type *type) {
    type = value_type_of(type);
    if (!type) return;
    if (is_optional_type(type)) type = optional_inner_type(type);  // e.g naming: ?Naming takes .kebab too
    if (!type) return;
    if (type->kind == TYPE_ENUM) {
        AstEnum *node = ((TypeEnum *)type)->node;
        for (int i = 0; i < node->enumerators.count; i++) {
            AstEnumerator *etor = ((AstEnumerator **)node->enumerators.items)[i];
            add_item(etor->name, "enumMember", value_detail(etor), NULL);
        }
        for (int i = 0; values_with_groups && i < node->groups.count; i++) {
            AstEnumerator *group = ((AstEnumerator **)node->groups.items)[i];
            add_item(group->name, "enumMember", value_detail(group), "A group: true for each of its values");
        }
    }
    if (type->kind == TYPE_STRUCT && ((TypeStruct *)type)->node->is_union) {
        AstStruct *node = ((TypeStruct *)type)->node;
        for (int i = 0; i < node->members->identifiers.count; i++) {
            AstIdentifier *variant = ((AstIdentifier **)node->members->identifiers.items)[i];
            if (is_visible_name(variant->name)) add_item(variant->name, "variant", variant->type ? type_to_str(variant->type) : "", NULL);
        }
    }
}

//
// Repairing the line that is being written, so it can be checked. 'isAdult(x => x.' is read as
// 'isAdult(x => x.complete__);': the lambda is then checked, and the type of x is known. The text before the position
// stays the same, so the offsets of the program are the same
//

#define COMPLETION_PLACEHOLDER "complete__"

// The brackets that are open at 'end' on the line from 'start', skipping strings and characters. Returns how many
static int open_brackets(const char *text, int start, int end, char *stack, int max) {
    int count = 0;
    for (int p = start; p < end; p++) {
        char c = text[p];
        if (c == '"' || c == '\'') {
            for (p++; p < end && text[p] != c; p++) {
                if (text[p] == '\\') p++;
            }
            continue;
        }
        if (c == '/' && p + 1 < end && text[p + 1] == '/') break; // A comment
        if (c == '(' || c == '[' || c == '{') {
            if (count < max) stack[count] = c;
            count++;
        }
        else if (c == ')' || c == ']' || c == '}') {
            if (count > 0) count--;
        }
    }
    return count < max ? count : max;
}

// The bracket that the line at 'line_start' is in, from the lines above, e.g the '{' of a struct literal whose members
// are on lines of their own. 0 when there is none. 'before' is the character before it, e.g '=' or '>' of '=>'
static char enclosing_bracket(const char *text, int line_start, char *before) {
    char stack[256];
    int  at[256];
    int  count = 0;
    for (int p = 0; p < line_start; p++) {
        char c = text[p];
        if (c == '"' || c == '\'') {
            for (p++; p < line_start && text[p] != c && text[p] != '\n'; p++) {
                if (text[p] == '\\') p++;
            }
            continue;
        }
        if (c == '/' && text[p + 1] == '/') { while (p < line_start && text[p] != '\n') p++; continue; }
        if (c == '(' || c == '[' || c == '{') { if (count < 256) { stack[count] = c; at[count] = p; } count++; }
        else if ((c == ')' || c == ']' || c == '}') && count > 0) count--;
    }
    if (count == 0 || count > 256) return 0;
    int b = at[count - 1];
    while (b > 0 && isspace((unsigned char)text[b - 1])) b--;
    *before = b > 0 ? text[b - 1] : 0;
    return stack[count - 1];
}

static char closer_of(char open) {
    return open == '(' ? ')' : open == '[' ? ']' : '}';
}

char *repair_for_completion(const char *path, char *text) {
    if (!text || !program_completion.enabled || !program_completion.path) return text;
    char *absolute = get_absolute_path(path);
    bool is_file = same_path(path, program_completion.path) || (absolute && same_path(absolute, program_completion.path));
    free(absolute);
    if (!is_file) return text;

    int length = strlen(text);
    int offset = offset_of(text, program_completion.line, program_completion.character);
    if (offset > length) return text;
    int line_start = offset;
    while (line_start > 0 && text[line_start - 1] != '\n') line_start--;
    int line_end = offset;
    while (line_end < length && text[line_end] != '\n') line_end++;

    // A comment or a string at the position isn't code
    for (int p = line_start; p + 1 < offset; p++) {
        if (text[p] == '/' && text[p + 1] == '/') return text;
    }

    int start = offset;
    while (start > 0 && is_name_char(text[start - 1])) start--;
    bool needs_name = start == offset && start > 0 && text[start - 1] == '.' && !(start > 1 && text[start - 2] == '.');

    // The brackets still open at the position, less the ones closed after it on the line, e.g by the editor
    char stack[32];
    int  open = open_brackets(text, line_start, offset, stack, 32);
    bool in_brackets = open > 0;
    int  rest_end = line_end;
    while (rest_end > offset && isspace((unsigned char)text[rest_end - 1])) rest_end--;
    for (int p = offset; p < rest_end && open > 0; p++) {
        char c = text[p];
        if (c == '"' || c == '\'') {
            for (p++; p < rest_end && text[p] != c; p++) {
                if (text[p] == '\\') p++;
            }
            continue;
        }
        if (c == '(' || c == '[' || c == '{') { if (open < 32) stack[open++] = c; }
        else if (c == ')' || c == ']' || c == '}') open--;
    }
    // A '{' alone that ends the line opens a block, e.g 'if x {', and isn't closed here. One after '=', ',', '(',
    // '[' or ':' is a struct literal, e.g 'p: Point = {'
    if (open == 1 && stack[0] == '{' && rest_end == offset) {
        int q = offset;
        while (q > line_start && isspace((unsigned char)text[q - 1])) q--;
        if (q > line_start && text[q - 1] == '{') {
            int b = q - 1;
            while (b > line_start && isspace((unsigned char)text[b - 1])) b--;
            char before = b > line_start ? text[b - 1] : 0;
            if (!strchr("=,([:", before) || before == 0) open = 0;
        }
    }
    // A member or an argument on a line of its own, e.g in a struct literal over lines, ends with a ',' instead of a ';'
    char before = 0;
    char bracket = enclosing_bracket(text, line_start, &before);
    bool in_list = bracket == '(' || bracket == '[' || (bracket == '{' && before && strchr("=>,([:", before));
    bool needs_comma = false;
    bool after_dot = start > 0 && text[start - 1] == '.';
    if (after_dot && open == 0 && rest_end == offset) needs_comma = in_list;
    if (!needs_name && !needs_comma && open == 0) return text;

    bool ends_statement = rest_end > offset && (text[rest_end - 1] == ';' || text[rest_end - 1] == '{');
    // A block that the line ends with, e.g case .rect { return s. }, ends without a ';'. A struct literal doesn't, e.g Point{x: a.}
    if (rest_end > offset && text[rest_end - 1] == '}' && open == 0) {
        int depth = 0, p = rest_end - 1;
        for (; p >= line_start; p--) {
            if (text[p] == '}') depth++;
            if (text[p] == '{' && --depth == 0) break;
        }
        char before_brace = p > line_start ? text[p - 1] : 0;
        if (p >= line_start && !is_name_char(before_brace) && !(before_brace && strchr("=,([:", before_brace))) ends_statement = true;
    }
    StringBuilder sb = sb_init(length + 64);
    sb_append(&sb, "%.*s", offset, text);
    if (needs_name)  sb_append(&sb, "%s", COMPLETION_PLACEHOLDER);
    if (needs_comma) sb_append(&sb, ",");
    sb_append(&sb, "%.*s", rest_end - offset, &text[offset]);
    for (int i = open - 1; i >= 0; i--) sb_append(&sb, "%c", closer_of(stack[i]));
    bool ends_member = rest_end > offset && text[rest_end - 1] == ',';
    if (in_brackets && open >= 0 && !ends_statement && !ends_member) sb_append(&sb, in_list ? "," : ";");
    sb_append(&sb, "%s", &text[rest_end]);
    free(text);
    return sb.buffer;
}

// Called by compile_program() after the program is checked
// The names of the condition of an #if (see apply_compile_time_ifs in parser.c), when the position is in one: from the
// #if on its line to the position, there is no '{'. True when it answered
static bool complete_compile_time_if(const char *text, int start) {
    int line = start;
    while (line > 0 && text[line - 1] != '\n') line--;
    int hash = -1;
    for (int i = line; i + 2 < start; i++) {
        if (text[i] == '#' && text[i + 1] == 'i' && text[i + 2] == 'f' && !is_name_char(text[i + 3])) hash = i;
        if (text[i] == '{' || text[i] == '}') hash = -1;
    }
    if (hash < 0) return false;

    // After 'OS == .' or 'ARCH != .': the values
    if (start > 0 && text[start - 1] == '.') {
        int p = start - 2;
        while (p > hash && (text[p] == ' ' || text[p] == '\t')) p--;
        if (p - 1 > hash && (text[p] == '=') && (text[p - 1] == '=' || text[p - 1] == '!')) p -= 2;
        else return true; // A '.' that isn't after a comparison has nothing
        while (p > hash && (text[p] == ' ' || text[p] == '\t')) p--;
        int end = p + 1;
        while (p > hash && is_name_char(text[p])) p--;
        int name_start = p + 1;
        int length = end - name_start;
        if (length == 2 && strncmp(&text[name_start], "OS", 2) == 0) {
            add_item("windows", "enumMember", "OS: Windows, the target unless --elf or --os linux is given", NULL);
            add_item("linux", "enumMember", "OS: Linux, with saad build --elf or --os linux", NULL);
        } else if (length == 4 && strncmp(&text[name_start], "ARCH", 4) == 0) {
            add_item("x64", "enumMember", "ARCH: x86-64", NULL);
        }
        return true;
    }

    add_item("OS", "constant", "The operating system of the target: .windows or .linux", "e.g `#if OS == .windows { ... }`");
    add_item("ARCH", "constant", "The processor of the target: .x64", "e.g `#if ARCH == .x64 { ... }`");
    add_item("CHECK_MEMORY", "constant", "If the program is built with --check-memory", "e.g `#if CHECK_MEMORY { ... }`");
    add_item("true", "keyword", "", NULL);
    add_item("false", "keyword", "", NULL);
    return true;
}

// The type of a literal that ends at 'end', e.g "Hellope", 'a', 42, 0xff, 2.5 or true. The type that 'x := literal' gives. NULL if
// there is no literal there
static Type *literal_type_before(Typer *typer, const char *text, int end) {
    if (end <= 0) return NULL;
    char last = text[end - 1];

    if (last == '"') {
        // The string must start the literal, not end one, e.g the " of 'f("a", b).'
        int quotes = 0;
        for (int p = end - 1; p >= 0 && text[p] != '\n'; p--) {
            if (text[p] == '"' && (p == 0 || text[p - 1] != '\\')) quotes++;
        }
        if (quotes % 2 != 0) return NULL;
        Type *string = typer->type_string ? (Type *)typer->type_string : (Type *)type_defn_string;
        return string;
    }
    if (last == '\'' && start_of_character(text, end - 1) != end - 1) return primitive_type(PRIMITIVE_CHAR);

    // A number: digits (and letters of hex, and _ and a '.' of a float) back to where it starts with a digit
    int start = end;
    while (start > 0 && (is_name_char(text[start - 1]) || (text[start - 1] == '.' && start > 1 && isdigit((unsigned char)text[start - 2])))) start--;
    if (start == end) return NULL;
    if (isdigit((unsigned char)text[start])) {
        bool is_hex = end - start > 1 && text[start] == '0' && (text[start + 1] == 'x' || text[start + 1] == 'b');
        for (int p = start; p < end; p++) {
            if (text[p] == '.' || (!is_hex && (text[p] == 'e' || text[p] == 'E'))) return primitive_type(PRIMITIVE_FLOAT);
        }
        return primitive_type(PRIMITIVE_INT);
    }

    // true and false
    int length = end - start;
    if ((length == 4 && strncmp(&text[start], "true", 4) == 0) || (length == 5 && strncmp(&text[start], "false", 5) == 0)) {
        return primitive_type(PRIMITIVE_BOOL);
    }
    return NULL;
}

void complete_program(Typer *typer, DynamicArray files) {
    program_completion.items = sb_init(4096);
    program_completion.item_count = 0;
    program_completion.signature = NULL;
    program_completion.missing_import = NULL;
    values_with_groups = false;

    AstFile *file = completion_file(files, program_completion.path);
    if (!file || !file->text) return;

    int offset = offset_of(file->text, program_completion.line, program_completion.character);
    AstBlock *scope = scope_at(file, offset);
    completing_file   = file;
    completing_offset = offset;
    completing_typer  = typer;
    typer->current_file = file;
    typer->parser->current_file = file;

    complete_signature(typer, file, scope, offset);

    // The name being written, and what is before it
    int start = offset;
    while (start > 0 && is_name_char(file->text[start - 1])) start--;

    // In the condition of an #if: OS and ARCH, and their values after e.g 'OS == .'
    if (complete_compile_time_if(file->text, start)) return;

    bool after_dot = start > 0 && file->text[start - 1] == '.' && !(start > 1 && file->text[start - 2] == '.');

    // An attribute, e.g '@pri' or '@json.Fi': the chain before the name starts with '@'
    int chain_start = start;
    while (chain_start > 0 && (is_name_char(file->text[chain_start - 1]) || file->text[chain_start - 1] == '.')) chain_start--;
    bool in_attribute = chain_start > 0 && file->text[chain_start - 1] == '@';
    if (in_attribute && !after_dot) {
        add_attributes(file, scope, chain_start);
        return;
    }

    if (!after_dot) {
        // The name of a field in a struct literal, e.g 'Point{x: 1, |'
        Literal literal;
        if (literal_at(typer, file, start, &literal) && !literal.in_value) {
            add_literal_fields(&literal, file->text, start);
            return;
        }
        add_parameter_names(typer, file, scope, start);
        add_names_in_scope(file, scope, start);
        return;
    }

    // a?.b: the members of the value inside the optional
    bool question = start > 1 && file->text[start - 2] == '?';
    int  dot      = question ? start - 2 : start - 1;

    // A literal before it, e.g "Hellope".hash() or 42.hash(): the members of its type
    Type *literal = question ? NULL : literal_type_before(typer, file->text, dot);
    if (literal) {
        add_members(typer, literal);
        return;
    }

    // A '.' with nothing before it, e.g 'status == .open', is a value of the type that is wanted there
    char before_dot = dot > 0 ? file->text[dot - 1] : 0;
    if (!question && !is_name_char(before_dot) && before_dot != ')' && before_dot != ']' && before_dot != '>') {
        add_values_of(expected_type_at(typer, file, scope, start - 1));
        return;
    }

    Segment segments[MAX_SEGMENTS];
    int count = read_chain(file->text, dot, segments);
    if (count <= 0) return;

    Target target;
    if (!resolve_chain(typer, scope, segments, count, &target)) return;
    if (question && target.type && is_optional_type(target.type)) target.type = optional_inner_type(target.type);
    // A namespace of the standard library that isn't imported, e.g the fmt of 'fmt.pr'. Its files are loaded anyway, so
    // its names are listed, and the editor imports it with the one that is chosen
    if (target.ns && target.ns->is_standard && target.ns != file->ns && !lookup_visible(scope, segments[0].name)) {
        program_completion.missing_import = target.ns->name;
    }
    if (target.ns && in_attribute) add_namespace_attributes(target.ns, file);
    else if (target.ns)        add_namespace_declarations(target.ns, file);
    else if (target.type_name) add_static_members(target.type_name);
    else if (target.primitive) {
        DynamicArray seen = da_init(8, sizeof(char *));
        add_type_members(target.primitive, &seen);
    }
    else                       add_members(typer, struct_of_unchecked_type(scope, target.type));
}

void write_completion_json(FILE *out) {
    StringBuilder missing = sb_init(32);
    json_write_string(&missing, program_completion.missing_import ? program_completion.missing_import : "");
    fprintf(out, "{\"version\": 1, \"items\": [%s\n], \"signature\": %s, \"missingImport\": %s}\n",
        program_completion.items.buffer ? program_completion.items.buffer : "",
        program_completion.signature ? program_completion.signature : "null", missing.buffer);
}
