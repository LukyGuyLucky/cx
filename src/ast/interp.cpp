#include "interp.h"

#include "decl.h"
#include "expr.h"
#include "stmt.h"
#pragma warning(push, 0)
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/Support/Casting.h>
#pragma warning(pop)

namespace cx {

namespace {

// Under unity builds anonymous-namespace symbols are visible across the whole
// translation unit, so names carry a prefix to avoid collisions.
thread_local llvm::SmallPtrSet<const FunctionDecl*, 8> comptimeActiveFunctions;

// Parameter bindings active during evaluateCall. expr.cpp consults these via
// lookupComptimeParam so a parameter reference inside a comptime body folds to
// its argument instead of failing the const-variable check.
thread_local const FunctionDecl* comptimeActiveCallee = nullptr;
thread_local llvm::ArrayRef<llvm::APSInt> comptimeActiveArgs;

// True when \p expr is a reference to one of \p callee's parameters.
//
// Compares by name rather than by pointer: getParams() may hand back a view
// over a copy, in which case &param would never equal the VarExpr's decl.
// Parameter names are unique within a function, so the name is a sound key.
bool comptimeIsParamOf(const Expr& expr, const FunctionDecl& callee) {
    if (expr.kind != ExprKind::VarExpr) return false;
    auto& varExpr = llvm::cast<VarExpr>(expr);
    // The callee body may not be typechecked yet when the caller is checked, so
    // `decl` can still be null; the identifier alone identifies the parameter.
    llvm::StringRef name = varExpr.identifier;
    if (varExpr.decl) {
        if (!llvm::isa<ParamDecl>(*varExpr.decl)) return false;
        name = llvm::cast<ParamDecl>(varExpr.decl)->getName();
    }
    for (const auto& candidate : callee.getParams()) {
        if (candidate.getName() == name) return true;
    }
    return false;
}

// Structural whitelist for the interpreter. Division and shifts are excluded
// on purpose: APSInt division by zero is undefined and shifting by a negative
// or oversized amount asserts, and neither can be reported from inside
// getConstantIntegerValue. Keeping them out preserves the contract that
// isComptimeCall() returning true means evaluateCall() succeeds.
bool comptimeExprSupported(const Expr& expr, const FunctionDecl& callee) {
    switch (expr.kind) {
    case ExprKind::IntLiteralExpr:
    case ExprKind::CharacterLiteralExpr:
        return true;
    case ExprKind::VarExpr:
        return comptimeIsParamOf(expr, callee);
    case ExprKind::UnaryExpr: {
        auto& unary = llvm::cast<UnaryExpr>(expr);
        switch (unary.op) {
        case Token::Plus:
        case Token::Minus:
        case Token::MinusWrap:
        case Token::Tilde:
            return comptimeExprSupported(unary.getOperand(), callee);
        default:
            return false;
        }
    }
    case ExprKind::BinaryExpr: {
        auto& binary = llvm::cast<BinaryExpr>(expr);
        switch (binary.op) {
        case Token::Plus:
        case Token::Minus:
        case Token::Star:
        case Token::And:
        case Token::Or:
        case Token::Xor:
        case Token::PlusWrap:
        case Token::MinusWrap:
        case Token::StarWrap:
        case Token::PlusSat:
        case Token::MinusSat:
        case Token::StarSat:
        case Token::Slash:
        case Token::Modulo:
        case Token::PositiveModulo:
            return comptimeExprSupported(binary.getLHS(), callee) &&
                   comptimeExprSupported(binary.getRHS(), callee);
        default:
            return false;
        }
    }
    case ExprKind::ImplicitCastExpr: {
        auto& cast = llvm::cast<ImplicitCastExpr>(expr);
        return cast.castKind == ImplicitCastExpr::NumericWiden &&
               cast.operand && comptimeExprSupported(*cast.operand, callee);
    }
    default:
        return false;
    }
}

// True when some divisor reachable from `expr` folds to zero under the
// currently bound comptime parameters. evaluateCall runs this after binding
// so its final getConstantIntegerValue() never hits the zero-divisor assert.
bool hasZeroDivisor(const Expr& expr) {
    if (auto* binary = llvm::dyn_cast<BinaryExpr>(&expr)) {
        if (hasZeroDivisor(binary->getLHS()) || hasZeroDivisor(binary->getRHS())) return true;
        switch (binary->op) {
        case Token::Slash:
        case Token::Modulo:
        case Token::PositiveModulo:
            return binary->getRHS().isFoldableIntConstant() &&
                   binary->getRHS().getConstantIntegerValue().isZero();
        default:
            return false;
        }
    }
    if (auto* unary = llvm::dyn_cast<UnaryExpr>(&expr)) {
        return hasZeroDivisor(unary->getOperand());
    }
    if (auto* cast = llvm::dyn_cast<ImplicitCastExpr>(&expr)) {
        return cast->operand && hasZeroDivisor(*cast->operand);
    }
    return false;
}

// Binds `args` just long enough to see whether the body divides by zero.
bool comptimeBodyHasZeroDivisor(const FunctionDecl& callee, llvm::ArrayRef<llvm::APSInt> args) {
    const FunctionDecl* savedCallee = comptimeActiveCallee;
    llvm::ArrayRef<llvm::APSInt> savedArgs = comptimeActiveArgs;
    comptimeActiveCallee = &callee;
    comptimeActiveArgs = args;
    auto* ret = llvm::cast<ReturnStmt>(callee.body->front());
    bool found = hasZeroDivisor(*ret->value);
    comptimeActiveCallee = savedCallee;
    comptimeActiveArgs = savedArgs;
    return found;
}

} // namespace

bool isComptimeBodySupported(const FunctionDecl& callee) {
    if (!callee.body || callee.body->size() != 1) return false;
    auto* ret = llvm::dyn_cast<ReturnStmt>(callee.body->front());
    if (!ret || !ret->value) return false;
    return comptimeExprSupported(*ret->value, callee);
}

bool isComptimeCall(const Expr& expr) {
    if (expr.kind != ExprKind::CallExpr) return false;
    const auto& call = llvm::cast<CallExpr>(expr);
    if (call.isMethodCall()) return false;

    auto* callee = llvm::dyn_cast_or_null<FunctionDecl>(call.calleeDecl);
    if (!callee || !callee->isComptime) return false;

    // 1b binds arguments positionally: no defaults, no packs, no receiver.
    auto params = callee->getParams();
    if (call.args.size() != params.size()) return false;
    for (const auto& param : params) {
        if (param.isPack) return false;
    }

    if (!isComptimeBodySupported(*callee)) return false;

    for (const auto& arg : call.args) {
        if (!arg.value || !arg.value->isFoldableIntConstant()) return false;
    }

    // A zero divisor makes evaluateCall() return nullopt, which the caller
    // turns into llvm_unreachable. Reject here so the call degrades to
    // ordinary evaluation instead.
    llvm::SmallVector<llvm::APSInt, 4> argValues;
    for (const auto& arg : call.args) argValues.push_back(arg.value->getConstantIntegerValue());
    if (comptimeBodyHasZeroDivisor(*callee, argValues)) return false;

    return true;
}

bool comptimeCallHasZeroDivisor(const Expr& expr) {
    if (expr.kind != ExprKind::CallExpr) return false;
    const auto& call = llvm::cast<CallExpr>(expr);
    if (call.isMethodCall()) return false;

    auto* callee = llvm::dyn_cast_or_null<FunctionDecl>(call.calleeDecl);
    if (!callee || !callee->isComptime) return false;
    if (!callee->body || callee->body->size() != 1) return false;
    auto* ret = llvm::dyn_cast<ReturnStmt>(callee->body->front());
    if (!ret || !ret->value) return false;

    llvm::SmallVector<llvm::APSInt, 4> argValues;
    for (const auto& arg : call.args) {
        if (!arg.value || !arg.value->isFoldableIntConstant()) return false;
        argValues.push_back(arg.value->getConstantIntegerValue());
    }
    return comptimeBodyHasZeroDivisor(*callee, argValues);
}

std::optional<llvm::APSInt> lookupComptimeParam(llvm::StringRef name) {
    if (!comptimeActiveCallee) return std::nullopt;
    size_t index = 0;
    for (const auto& candidate : comptimeActiveCallee->getParams()) {
        if (candidate.getName() == name) {
            if (index < comptimeActiveArgs.size()) return comptimeActiveArgs[index];
            return std::nullopt;
        }
        ++index;
    }
    return std::nullopt;
}

std::optional<llvm::APSInt> lookupComptimeParam(const Decl& decl) {
    if (!llvm::isa<ParamDecl>(decl)) return std::nullopt;
    return lookupComptimeParam(llvm::cast<ParamDecl>(decl).getName());
}

std::optional<llvm::APSInt> evaluateCall(const FunctionDecl& callee,
                                         llvm::ArrayRef<llvm::APSInt> args) {
    if (!isComptimeBodySupported(callee)) return std::nullopt;

    // Recursion guard: const N = f(); comptime int f() { return N; }
    if (!comptimeActiveFunctions.insert(&callee).second) return std::nullopt;

    struct BindScope {
        const FunctionDecl* savedCallee;
        llvm::ArrayRef<llvm::APSInt> savedArgs;
        const FunctionDecl* callee;
        ~BindScope() {
            comptimeActiveCallee = savedCallee;
            comptimeActiveArgs = savedArgs;
            comptimeActiveFunctions.erase(callee);
        }
    } scope{comptimeActiveCallee, comptimeActiveArgs, &callee};

    comptimeActiveCallee = &callee;
    comptimeActiveArgs = args;

    auto* ret = llvm::cast<ReturnStmt>(callee.body->front());
    if (hasZeroDivisor(*ret->value)) return std::nullopt;
    return ret->value->getConstantIntegerValue();
}

} // namespace cx