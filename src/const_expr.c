#include "scope.h"

typedef struct ConstEvaluator {
    Parser *parser;
} ConstEvaluator;


ConstEvaluator const_evaluator_init(Parser *parser) {
    ConstEvaluator ce = {0};
    ce.parser  = parser;
    return ce;
}


AstExpr *simplify_expression(ConstEvaluator *ce, AstBlock *scope, AstExpr *expr);


AstExpr *make_literal_integer(ConstEvaluator *ce, long long value) {
    AstLiteral *lit          = ast_allocate(ce->parser, sizeof(AstLiteral));
    lit->head.head.kind      = AST_LITERAL;
    lit->head.head.file      = ce->parser->current_file;
    lit->head.type            = primitive_type(PRIMITIVE_INT);
    lit->kind                = LITERAL_INTEGER;
    lit->as.value.integer    = value;
    return (AstExpr *)(lit);
}

AstExpr *make_literal_float(ConstEvaluator *ce, double value) {
    AstLiteral *lit          = ast_allocate(ce->parser, sizeof(AstLiteral));
    lit->head.head.kind      = AST_LITERAL;
    lit->head.head.file      = ce->parser->current_file;
    lit->head.type           = primitive_type(PRIMITIVE_FLOAT);
    lit->kind                = LITERAL_FLOAT;
    lit->as.value.floating   = value;
    return (AstExpr *)(lit);
}

AstExpr *make_literal_boolean(ConstEvaluator *ce, bool value) {
    AstLiteral *lit          = ast_allocate(ce->parser, sizeof(AstLiteral));
    lit->head.head.kind      = AST_LITERAL;
    lit->head.head.file      = ce->parser->current_file;
    lit->head.type           = primitive_type(PRIMITIVE_BOOL);
    lit->kind                = LITERAL_BOOLEAN;
    lit->as.value.boolean    = value;
    return (AstExpr *)(lit);
}

AstExpr *simplify_binary(ConstEvaluator *ce, AstBlock *scope, AstBinary *bin) {
    AstExpr *left_expr  = simplify_expression(ce, scope, bin->left);
    AstExpr *right_expr = simplify_expression(ce, scope, bin->right);

    if (left_expr->head.kind != AST_LITERAL)  return (AstExpr *)(bin);
    if (right_expr->head.kind != AST_LITERAL) return (AstExpr *)(bin);

    AstLiteral *left =  (AstLiteral *)(left_expr);
    AstLiteral *right = (AstLiteral *)(right_expr);

    if (left->kind == LITERAL_IDENTIFIER || right->kind == LITERAL_IDENTIFIER) return (AstExpr *)(bin);

    TokenType op = bin->operator;
    if (op == '+') {
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_INTEGER) return make_literal_integer(ce, left->as.value.integer + right->as.value.integer);
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_FLOAT)     return make_literal_float(ce,   left->as.value.floating + right->as.value.floating);
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_FLOAT)   return make_literal_float(ce,   (double)(left->as.value.integer) + right->as.value.floating); // @Incompelte - double casting here might overflow. Check for it??? 
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_INTEGER)   return make_literal_float(ce,   left->as.value.floating + (double)(right->as.value.integer)); // @Incompelte - double casting here might overflow. Check for it??? 
    }
    if (op == '-') {
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_INTEGER) return make_literal_integer(ce, left->as.value.integer - right->as.value.integer);
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_FLOAT)     return make_literal_float(ce,   left->as.value.floating - right->as.value.floating);
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_FLOAT)   return make_literal_float(ce,   (double)(left->as.value.integer) - right->as.value.floating); // @Incompelte - double casting here might overflow. Check for it??? 
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_INTEGER)   return make_literal_float(ce,   left->as.value.floating - (double)(right->as.value.integer)); // @Incompelte - double casting here might overflow. Check for it??? 
    }
    if (op == '*') {
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_INTEGER) return make_literal_integer(ce, left->as.value.integer * right->as.value.integer);
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_FLOAT)     return make_literal_float(ce,   left->as.value.floating * right->as.value.floating);
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_FLOAT)   return make_literal_float(ce,   (double)(left->as.value.integer) * right->as.value.floating); // @Incompelte - double casting here might overflow. Check for it??? 
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_INTEGER)   return make_literal_float(ce,   left->as.value.floating * (double)(right->as.value.integer)); // @Incompelte - double casting here might overflow. Check for it??? 
    }
    if (op == '/') {
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_INTEGER) return make_literal_integer(ce, left->as.value.integer / right->as.value.integer);
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_FLOAT)     return make_literal_float(ce,   left->as.value.floating / right->as.value.floating);
        if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_FLOAT)   return make_literal_float(ce,   (double)(left->as.value.integer) / right->as.value.floating); // @Incompelte - double casting here might overflow. Check for it??? 
        if (left->kind == LITERAL_FLOAT && right->kind == LITERAL_INTEGER)   return make_literal_float(ce,   left->as.value.floating / (double)(right->as.value.integer)); // @Incompelte - double casting here might overflow. Check for it??? 
    }

    if (op == TOKEN_LOGICAL_OR)  return make_literal_boolean(ce, left->as.value.boolean || right->as.value.boolean);
    if (op == TOKEN_LOGICAL_AND) return make_literal_boolean(ce, left->as.value.boolean && right->as.value.boolean);

    // The bits of integers, e.g Flags :: 0x0100 | 0x0001
    if (left->kind == LITERAL_INTEGER && right->kind == LITERAL_INTEGER) {
        long long a = left->as.value.integer, b = right->as.value.integer;
        if (op == '|') return make_literal_integer(ce, a | b);
        if (op == '&') return make_literal_integer(ce, a & b);
        if (op == '^') return make_literal_integer(ce, a ^ b);
        if (op == '%' && b != 0) return make_literal_integer(ce, a % b);
        if (op == TOKEN_BITWISE_SHIFT_LEFT  && b >= 0 && b < 64) return make_literal_integer(ce, (long long)((unsigned long long)a << b));
        if (op == TOKEN_BITWISE_SHIFT_RIGHT && b >= 0 && b < 64) return make_literal_integer(ce, a >> b);
    }

    // Not folded: it is checked as an expression that isn't constant
    return (AstExpr *)(bin);
}

bool is_untyped_type(Type *type);

// An integer of the type, wrapped to its size like at runtime, e.g 300 as u8 is 44 and ~(0 as u64) is the biggest u64
static AstExpr *integer_of_type(ConstEvaluator *ce, long long value, Type *type) {
    AstLiteral *result = (AstLiteral *)make_literal_integer(ce, value);
    if (type == NULL || type->kind != TYPE_INTEGER || is_untyped_type(type)) return (AstExpr *)result;
    PrimitiveKind kind = ((TypePrimitive *)type)->kind;
    bool is_signed = kind == PRIMITIVE_I8 || kind == PRIMITIVE_I16 || kind == PRIMITIVE_I32 || kind == PRIMITIVE_I64 || kind == PRIMITIVE_INT;
    int bits = type->size * 8;
    if (bits < 64) {
        unsigned long long mask = (1ULL << bits) - 1;
        unsigned long long bits_of = (unsigned long long)value & mask;
        if (is_signed && (bits_of >> (bits - 1)) & 1) value = (long long)(bits_of | ~mask);   // Negative
        else value = (long long)bits_of;
    } else if (!is_signed && value < 0) {
        result->as.flags |= VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER;
    }
    result->as.value.integer = value;
    result->head.type = type;
    return (AstExpr *)result;
}

AstExpr *simplify_unary(ConstEvaluator *ce, AstBlock *scope, AstUnary *unary) {
    AstExpr *sub_expr = simplify_expression(ce, scope, unary->expr);

    if (sub_expr->head.kind != AST_LITERAL) return (AstExpr *)(sub_expr);

    AstLiteral *lit = (AstLiteral *)(sub_expr);
    if (lit->kind == LITERAL_IDENTIFIER) return (AstExpr *)(sub_expr);

    if (unary->operator == OP_UNARY_MINUS) {
        if (lit->kind == LITERAL_INTEGER) {
            if (lit->as.flags & VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER) {
                XXX;
            }
            return make_literal_integer(ce, -lit->as.value.integer);
        }
        if (lit->kind == LITERAL_FLOAT) {
            return make_literal_float(ce, -lit->as.value.floating);
        }

        XXX; // Shouldn't happen
    }
    if (unary->operator == OP_NOT) {
        if (lit->kind == LITERAL_BOOLEAN) {
            return make_literal_boolean(ce, !lit->as.value.boolean);
        }

        XXX; // Shouldn't happen
    }
    if (unary->operator == OP_BITWISE_NOT && lit->kind == LITERAL_INTEGER) {
        // The bits flipped, in the type of the value, e.g ~(0 as u64) is the biggest u64
        return integer_of_type(ce, ~lit->as.value.integer, lit->head.type);
    }

    fprintf(stderr, "Unhandled cases in simplify_unary()\n");
    exit(1);
}

AstExpr *simplify_struct_literal(ConstEvaluator *ce, AstBlock *scope, AstStructLiteral *lit) {
    for (int i = 0; i < lit->initializers.count; i++) {
        AstStructInitializer *init = ((AstStructInitializer **)lit->initializers.items)[i];

        AstExpr *const_expr = simplify_expression(ce, scope, init->value);
        if (!const_expr) return NULL;


        if (const_expr->head.kind != AST_LITERAL && const_expr->head.kind != AST_STRUCT_LITERAL && const_expr->head.kind != AST_ARRAY_LITERAL) {
            report_error_ast(ce->parser, LABEL_ERROR, (Ast *) init, "Non-constant literal in a constant struct");
            return NULL;
        }

        init->value = const_expr;
    }

    return (AstExpr *) lit;
}

AstExpr *simplify_array_literal(ConstEvaluator *ce, AstBlock *scope, AstArrayLiteral*lit) {
    for (int i = 0; i < lit->expressions.count; i++) {
        AstExpr **expr_ptr = &((AstExpr **)lit->expressions.items)[i];
        AstExpr *expr = *expr_ptr;

        AstExpr *const_expr = simplify_expression(ce, scope, expr);
        if (!const_expr) return NULL;

        if (const_expr->head.kind != AST_LITERAL && const_expr->head.kind != AST_STRUCT_LITERAL && const_expr->head.kind != AST_ARRAY_LITERAL) {
            report_error_ast(ce->parser, LABEL_ERROR, (Ast *) expr, "Non-constant literal in a constant array literal");
            return NULL;
        }

        *expr_ptr = const_expr;
    }

    return (AstExpr *) lit;
}

AstExpr *simplify_expression(ConstEvaluator *ce, AstBlock *scope, AstExpr *expr) {
    switch (expr->head.kind) {
        case AST_FUNCTION_CALL: return expr;
        case AST_FUNCTION_DEFN: return expr;
        case AST_BINARY:        return simplify_binary(ce, scope, (AstBinary *)(expr));
        case AST_UNARY:         return simplify_unary(ce, scope, (AstUnary *)(expr));
        case AST_LITERAL: {
            AstLiteral *lit = (AstLiteral *)(expr);

            if (lit->kind == LITERAL_IDENTIFIER) {
                // The identifier the typer resolved it to, e.g a constant of another namespace, or else by its name here
                AstIdentifier *ident = lit->as.value.identifier.resolved_identifier;
                if (!ident) ident = lookup_from_scope(ce->parser, scope, lit->as.value.identifier.name);
                if (ident && (ident->flags & IDENTIFIER_IS_CONSTANT) && ident->value) {
                    // The value is evaluated where the constant is declared, e.g 'Half :: Size / 2' of a namespace
                    return simplify_expression(ce, ident->scope ? ident->scope : scope, ident->value);
                }
            }

            return expr;
        }
        case AST_CAST: {
            AstCast *cast = (AstCast *)expr;
            AstExpr *inner = simplify_expression(ce, scope, cast->expr);
            // An integer keeps the type it is cast to, e.g 0 as u64
            if (inner && inner->head.kind == AST_LITERAL && ((AstLiteral *)inner)->kind == LITERAL_INTEGER && cast->cast_to && cast->cast_to->kind == TYPE_INTEGER) {
                return integer_of_type(ce, ((AstLiteral *)inner)->as.value.integer, cast->cast_to);
            }
            return inner;
        }
        case AST_TYPE_VALUE: return expr;
        case AST_RUN:
            return expr->replacement ? expr->replacement : expr; // Its value, from the interpreter
        case AST_STRUCT_LITERAL: {
            AstStructLiteral *lit = (AstStructLiteral *) expr;
            return simplify_struct_literal(ce, scope, lit);
        }
        case AST_ARRAY_LITERAL: {
            AstArrayLiteral *lit = (AstArrayLiteral *) expr;
            return simplify_array_literal(ce, scope, lit);
        }
        case AST_ENUM_LITERAL: {
            AstEnumLiteral *lit = (AstEnumLiteral *)(expr);
            if (lit->enum_member->head.kind == AST_IDENTIFIER) {
                AstIdentifier *member = (AstIdentifier *) lit->enum_member; // .count, .names or .values
                if (strcmp(member->name, "count") == 0) return make_literal_integer(ce, ((AstEnum *) member->decl)->enumerators.count);
                return expr;
            }
            return make_literal_integer(ce, lit->enum_member->value); // @Note - Potential loss of enum information
        }
        case AST_MEMBER_ACCESS: {
            AstMemberAccess *ma = (AstMemberAccess *)(expr);

            // A constant of a namespace, e.g [game.MaxCars]f32. The typer made it the identifier of the constant
            if (ma->head.replacement) return simplify_expression(ce, scope, ma->head.replacement);

            if (ma->access_kind == MEMBER_ACCESS_ENUM_MEMBER) {
                if (ma->enum_member->head.kind == AST_IDENTIFIER) {
                    // A static member of the enum: count, names or values. Only count is a constant, e.g [Color.count]int
                    AstIdentifier *member = (AstIdentifier *) ma->enum_member;
                    if (strcmp(member->name, "count") == 0) {
                        AstEnum *ast_enum = (AstEnum *) member->decl;
                        return make_literal_integer(ce, ast_enum->enumerators.count);
                    }
                    return expr;
                }
                return make_literal_integer(ce, ma->enum_member->value); // @Note - Potential loss of enum information
            }

            return expr;
        }
        case AST_RANGE_EXPR:
        default:
            fprintf(stderr, "%s:%d: compiler-error: Unhandled cases in 'simplify_expression'. Expression was of type %s", __FILE__, __LINE__, ast_to_str((Ast *)expr));
            return expr;
    }
}
