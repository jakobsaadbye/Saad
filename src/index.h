#ifndef INDEX_H
#define INDEX_H

//
// The index of a program, for editors: where every name is declared, and where it is used. 'saad index' writes it as JSON,
// see docs/lsp.md. The typer adds a use with index_*_use() where it finds out what a name refers to
//

#include "ast.h"

typedef struct IndexSymbol {
    AstFile    *file;
    Pos         name_start;  // The name in the declaration
    Pos         name_end;
    Pos         start;       // The whole declaration e.g the function with its body
    Pos         end;
    char       *name;
    const char *kind;        // "function", "method", "struct", "union", "enum", "enumMember", "field", "variant", "constant",
                             // "variable", "global", "parameter", "typeAlias" or "typeParameter"
    char       *detail;      // e.g the signature of a function or the type of a variable
    int         container;   // The symbol it is in e.g the struct of a member, or -1
} IndexSymbol;

typedef struct IndexReference {
    AstFile *file;
    Pos      start;
    Pos      end;
    int      symbol;
} IndexReference;

// A use of a name as the type a check of its kind narrows it to, e.g the s of s.radius after 'if s.kind == .circle'. A
// hover shows that type, and completion gives its members
typedef struct NarrowedUse {
    AstFile *file;
    int      start;  // The offsets of the name
    int      end;
    Type    *type;
} NarrowedUse;

typedef struct Index {
    bool         enabled;    // Only 'saad index' records anything
    bool         narrowings; // Record the narrowed uses: 'saad index' and 'saad complete'
    DynamicArray narrowed;   // of NarrowedUse
    bool         with_std;   // Also write the uses in the standard library, and its declarations that the program doesn't use: 'saad index --std'
    bool         all_std;    // Check every namespace of the standard library with the program, so the uses in all of it are known: 'saad index --all-std'
    char        *std_path;   // Absolute path of the standard library
    AstFile     *main_file;  // A file of the standard library is part of the program when it is the main file or in its namespace
    DynamicArray symbols;    // of IndexSymbol
    DynamicArray references; // of IndexReference
} Index;

extern Index program_index;

void index_identifier_use(Ast *site, AstIdentifier *ident);
void index_spelled_use(Ast *site, AstIdentifier *ident, const char *spelled); // A use written as another name, e.g the 'type' of User.type, a use of TypeStruct
void index_operator_use(AstFile *file, Pos from, Pos to, const char *spelled, AstIdentifier *op);
bool is_std_file(AstFile *file);
void index_type_name_use(Ast *site, AstIdentifier *ident);
void index_name_use(Ast *site, Pos start, Pos end, AstIdentifier *ident);
void index_enumerator_use(Ast *site, AstEnumerator *etor);
int  index_identifier(AstIdentifier *ident);
void index_insert_piece(AstFile *file, Pos keyword, AstFile *generated, int code_start, int code_end);
char *enumerator_detail(AstEnumerator *etor);
void index_narrowed_use(Ast *site, Type *type);
Type *narrowed_use_at(AstFile *file, int start);
void index_namespace_use(Ast *site, Pos start, Pos end, Namespace *ns, const char *spelled);

#endif
