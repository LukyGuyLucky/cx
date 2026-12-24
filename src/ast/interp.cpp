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
	
// Local variable bindings active during evaluateCall. Keyed by name because a
// local's VarDecl may not be bound yet while the callee body is being checked.
using ComptimeLocals = llvm::SmallVector<std::pair<llvm::StringRef, llvm::APSInt>, 8>;
thread_local ComptimeLocals* comptimeActiveLocals = nullptr;

// Names of locals declared so far in the comptime body under inspection.
thread_local const llvm::SmallVectorImpl<llvm::StringRef>* comptimeVisibleLocals = nullptr;

// True when \p expr is a reference to one of \p callee's parameters.
//
// Compares by name rather than by pointer: getParams() may hand back a view
// over a copy, in which case &param would never equal the VarExpr's decl.
// Parameter names are unique within a function, so the name is a sound key.
// True when \p expr names a parameter or a local variable of \p callee.
//
// Parameters compare by name: getParams() may hand back a view over a copy, so
// &param would never equal the VarExpr's decl. Locals compare against the set
// collected by isComptimeBodySupported, again by name, because `decl` can still
// be null while the callee body is being checked.
bool comptimeIsParamOf(const Expr& expr, const FunctionDecl& callee) {
    if (expr.kind != ExprKind::VarExpr) return false;
    auto& varExpr = llvm::cast<VarExpr>(expr);
    llvm::StringRef name = varExpr.identifier;
    if (varExpr.decl) {
        if (auto* param = llvm::dyn_cast<ParamDecl>(varExpr.decl)) {
            name = param->getName();
        } else if (auto* var = llvm::dyn_cast<VarDecl>(varExpr.decl)) {
            name = var->getName();
        } else {
            return false;
        }
    }
    for (const auto& candidate : callee.getParams()) {
        if (candidate.getName() == name) return true;
    }
    if (comptimeVisibleLocals) {
        for (llvm::StringRef local : *comptimeVisibleLocals) {
            if (local == name) return true;
        }
    }
    return false;
}

bool comptimeConditionSupported(const Expr& expr, const FunctionDecl& callee);

bool comptimeBodyHasZeroDivisor(const FunctionDecl& callee, llvm::ArrayRef<llvm::APSInt> args);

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
    case ExprKind::CallExpr: {
        auto& call = llvm::cast<CallExpr>(expr);
        if (call.isMethodCall()) return false;
        auto* called = llvm::dyn_cast_or_null<FunctionDecl>(call.calleeDecl);
        if (!called) return false;
        if (!called->isComptime) return false;
        auto params = called->getParams();
        if (call.args.size() != params.size()) return false;
        for (const auto& param : params) {
            if (param.isPack) return false;
        }
        if (!isComptimeBodySupported(*called)) return false;
        // Arguments evaluate in the enclosing body, so their parameters belong
        // to `callee`, not to `called`.
        for (const auto& arg : call.args) {
            if (!arg.value) return false;
            if (!comptimeExprSupported(*arg.value, callee)) return false;
        }
        
        return true;
    }
    
    case ExprKind::IfExpr: {
        auto& ifExpr = llvm::cast<IfExpr>(expr);
        return comptimeConditionSupported(*ifExpr.condition, callee) &&
               comptimeExprSupported(*ifExpr.thenExpr, callee) &&
               comptimeExprSupported(*ifExpr.elseExpr, callee);
    }
    default:
        return false;
    }
}

// Conditions fold through getConstantBoolValue, which already evaluates
// comparisons, !, && and ||. Kept separate from the integer whitelist because
// a comparison yields bool and getConstantIntegerValue() would hit
// llvm_unreachable on it.
bool comptimeConditionSupported(const Expr& expr, const FunctionDecl& callee) {
    switch (expr.kind) {
    case ExprKind::BoolLiteralExpr:
        return true;
    case ExprKind::UnaryExpr: {
        auto& unary = llvm::cast<UnaryExpr>(expr);
        if (unary.op != Token::Not) return false;
        return comptimeConditionSupported(unary.getOperand(), callee);
    }
    case ExprKind::BinaryExpr: {
        auto& binary = llvm::cast<BinaryExpr>(expr);
        switch (binary.op) {
        case Token::AndAnd:
        case Token::OrOr:
            return comptimeConditionSupported(binary.getLHS(), callee) &&
                   comptimeConditionSupported(binary.getRHS(), callee);
        case Token::Equal:
        case Token::NotEqual:
        case Token::Less:
        case Token::LessOrEqual:
        case Token::Greater:
        case Token::GreaterOrEqual:
            return comptimeExprSupported(binary.getLHS(), callee) &&
                   comptimeExprSupported(binary.getRHS(), callee);
        default:
            return false;
        }
    }
    case ExprKind::ImplicitCastExpr: {
        auto& cast = llvm::cast<ImplicitCastExpr>(expr);
        return cast.castKind != ImplicitCastExpr::UserConversion &&
               cast.operand && comptimeConditionSupported(*cast.operand, callee);
    }
    case ExprKind::IfExpr: {
        auto& ifExpr = llvm::cast<IfExpr>(expr);
        return comptimeConditionSupported(*ifExpr.condition, callee) &&
               comptimeConditionSupported(*ifExpr.thenExpr, callee) &&
               comptimeConditionSupported(*ifExpr.elseExpr, callee);
    }
    default:
        return false;
    }
}

// Tracks (callee, args) pairs currently being inspected for division. A repeat
// means the recursion closed on itself; report "no divisor" so a function that
// merely recurses is not rejected outright.
thread_local llvm::SmallVector<std::pair<const FunctionDecl*, llvm::SmallVector<llvm::APSInt, 4>>, 8>
    comptimeZeroDivisorStack;

bool comptimeSameCall(const FunctionDecl& callee, llvm::ArrayRef<llvm::APSInt> args) {
    for (const auto& entry : comptimeZeroDivisorStack) {
        if (entry.first != &callee || entry.second.size() != args.size()) continue;
        bool same = true;
        for (size_t i = 0; i < args.size(); ++i) {
            if (entry.second[i] != args[i]) { same = false; break; }
        }
        if (same) return true;
    }
    return false;
}



// Folds an integer that may be a literal, a comptime parameter, or a local
// already bound in the active frame. Returns nullopt when none applies, so
// non-comptime paths degrade to "no divisor known" rather than trapping.
std::optional<llvm::APSInt> tryFoldComptimeInt(const Expr& expr) {
    if (expr.isFoldableIntConstant()) return expr.getConstantIntegerValue();
    if (auto* var = llvm::dyn_cast<VarExpr>(&expr)) {
        return lookupComptimeParam(var->identifier);
    }
    if (auto* cast = llvm::dyn_cast<ImplicitCastExpr>(&expr)) {
        if (cast->operand) return tryFoldComptimeInt(*cast->operand);
    }
    if (auto* bin = llvm::dyn_cast<BinaryExpr>(&expr)) {
        auto lhs = tryFoldComptimeInt(bin->getLHS());
        auto rhs = tryFoldComptimeInt(bin->getRHS());
        if (!lhs || !rhs) return std::nullopt;
        unsigned width = std::max(lhs->getBitWidth(), rhs->getBitWidth());
        llvm::APSInt a = lhs->extend(width);
        llvm::APSInt b = rhs->extend(width);
        switch (bin->op) {
        case Token::Plus:  return a + b;
        case Token::Minus: return a - b;
        case Token::Star:  return a * b;
        case Token::Slash:
            if (b.isZero()) return std::nullopt;
            return std::optional<llvm::APSInt>(a / b);
        case Token::Modulo:
        case Token::PositiveModulo:
            if (b.isZero()) return std::nullopt;
            return std::optional<llvm::APSInt>(a % b);
        default:
            return std::nullopt;
        }
    }
    if (auto* call = llvm::dyn_cast<CallExpr>(&expr)) {
        auto* callee = llvm::dyn_cast_or_null<FunctionDecl>(call->calleeDecl);
        if (!callee || !callee->isComptime) return std::nullopt;
        llvm::SmallVector<llvm::APSInt, 4> values;
        for (const auto& arg : call->args) {
            if (!arg.value) return std::nullopt;
            auto v = tryFoldComptimeInt(*arg.value);
            if (!v) return std::nullopt;
            values.push_back(*v);
        }
        return evaluateCall(*callee, values);
    }
    return std::nullopt;
}

bool hasZeroDivisor(const Expr& expr) {
    if (auto* binary = llvm::dyn_cast<BinaryExpr>(&expr)) {
        if (hasZeroDivisor(binary->getLHS()) || hasZeroDivisor(binary->getRHS())) return true;
        switch (binary->op) {
        case Token::Slash:
        case Token::Modulo:
        case Token::PositiveModulo: {
            auto rhs = tryFoldComptimeInt(binary->getRHS());
            return rhs && rhs->isZero();
        }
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

    if (auto* call = llvm::dyn_cast<CallExpr>(&expr)) {
        auto* called = llvm::dyn_cast_or_null<FunctionDecl>(call->calleeDecl);
        if (!called || !called->body || called->body->empty()) return true;
        bool sawReturn = false;
        for (Stmt* s : *called->body) {
            if (llvm::isa<VarStmt>(s)) {
                if (sawReturn) return true;
                continue;
            }
            if (llvm::isa<ReturnStmt>(s)) {
                if (sawReturn) return true;
                sawReturn = true;
                continue;
            }
            return true;
        }
        if (!sawReturn) return true;
        llvm::SmallVector<llvm::APSInt, 4> values;
        for (const auto& arg : call->args) {
            if (!arg.value || !arg.value->isFoldableIntConstant()) return true;
            values.push_back(arg.value->getConstantIntegerValue());
        }
        if (comptimeSameCall(*called, values)) return false;
        comptimeZeroDivisorStack.emplace_back(called, values);
        bool found = comptimeBodyHasZeroDivisor(*called, values);
        comptimeZeroDivisorStack.pop_back();
        return found;
    }
	return false;
}
// Binds `args` just long enough to see whether the body divides by zero.
//
// Locals are bound in declaration order and become visible to later
// initializers, mirroring evaluateCall. Without this, `int z = 0; return x / z;`
// passes the pre-scan and traps inside APInt division.
bool comptimeBodyHasZeroDivisor(const FunctionDecl& callee, llvm::ArrayRef<llvm::APSInt> args) {
    if (!callee.body || callee.body->empty()) return false;

    const FunctionDecl* savedCallee = comptimeActiveCallee;
    llvm::ArrayRef<llvm::APSInt> savedArgs = comptimeActiveArgs;
    ComptimeLocals* savedLocals = comptimeActiveLocals;
    struct Restore {
        const FunctionDecl* callee;
        llvm::ArrayRef<llvm::APSInt> args;
        ComptimeLocals* locals;
        ~Restore() {
            comptimeActiveCallee = callee;
            comptimeActiveArgs = args;
            comptimeActiveLocals = locals;
        }
    } restore{savedCallee, savedArgs, savedLocals};

    comptimeActiveCallee = &callee;
    comptimeActiveArgs = args;
    ComptimeLocals locals;
    comptimeActiveLocals = &locals;

    for (Stmt* stmt : *callee.body) {
        if (auto* varStmt = llvm::dyn_cast<VarStmt>(stmt)) {
            for (const VarDecl* decl : varStmt->decls) {
                if (!decl->initializer) return true;
                if (hasZeroDivisor(*decl->initializer)) return true;
                auto value = tryFoldComptimeInt(*decl->initializer);
                if (!value) return true;
                locals.emplace_back(decl->getName(), *value);
            }
            continue;
        }
        if (auto* ifStmt = llvm::dyn_cast<IfStmt>(stmt)) {
            if (hasZeroDivisor(*ifStmt->condition)) return true;
            auto* thenRet = llvm::cast<ReturnStmt>(ifStmt->thenBody[0]);
            if (thenRet->value && hasZeroDivisor(*thenRet->value)) return true;
            if (!ifStmt->elseBody.empty()) {
                auto* elseRet = llvm::cast<ReturnStmt>(ifStmt->elseBody[0]);
                if (elseRet->value && hasZeroDivisor(*elseRet->value)) return true;
            }
            continue;
        }
        if (auto* exprStmt = llvm::dyn_cast<ExprStmt>(stmt)) {
            auto* assign = llvm::cast<BinaryExpr>(exprStmt->expr);
            if (hasZeroDivisor(assign->getRHS())) return true;
            auto value = tryFoldComptimeInt(assign->getRHS());
            if (!value) return true;
            auto& lhs = llvm::cast<VarExpr>(assign->getLHS());
            locals.emplace_back(lhs.identifier, *value);
            continue;
        }
        if (auto* forStmt = llvm::dyn_cast<ForStmt>(stmt)) {
            if (hasZeroDivisor(*forStmt->condition)) return true;
            constexpr int kMaxWhileIterations = 10000;
            int iterations = 0;
            while (forStmt->condition->getConstantBoolValue()) {
                if (++iterations > kMaxWhileIterations) return true;
                for (Stmt* bodyStmt : forStmt->body) {
                    auto* bodyExpr = llvm::cast<ExprStmt>(bodyStmt);
                    auto* assign = llvm::cast<BinaryExpr>(bodyExpr->expr);
                    if (hasZeroDivisor(assign->getRHS())) return true;
                    auto value = tryFoldComptimeInt(assign->getRHS());
                    if (!value) return true;
                    auto& lhs = llvm::cast<VarExpr>(assign->getLHS());
                    locals.emplace_back(lhs.identifier, *value);
                }
            }
            continue;
        }
        if (auto* ret = llvm::dyn_cast<ReturnStmt>(stmt)) {
            return ret->value && hasZeroDivisor(*ret->value);
        }
    }
    return false;
}

} // namespace

// While checking fib, its body mentions fib; re-entering the same declaration
// would recurse forever. Treating the in-progress check as successful is sound
// because the outermost check still has to pass on its own.
thread_local llvm::SmallPtrSet<const FunctionDecl*, 8> comptimeCheckingFunctions;

bool isComptimeBodySupported(const FunctionDecl& callee) {
    if (!callee.body || callee.body->empty()) return false;

    // Shape gate: any number of leading VarStmt declarations, each with an
    // initializer, followed by exactly one ReturnStmt. Nothing may follow it.
    const ReturnStmt* ret = nullptr;
    for (Stmt* stmt : *callee.body) {
        if (auto* varStmt = llvm::dyn_cast<VarStmt>(stmt)) {
            if (ret) return false;
            for (const VarDecl* decl : varStmt->decls) {
                if (!decl->initializer) return false;
            }
            continue;
        }
        if (auto* ifStmt = llvm::dyn_cast<IfStmt>(stmt)) {
            if (ret) return false;
            if (ifStmt->isBinding) return false;
            if (ifStmt->thenBody.size() != 1) return false;
            auto* thenRet = llvm::dyn_cast<ReturnStmt>(ifStmt->thenBody[0]);
            if (!thenRet || !thenRet->value) return false;
            if (!ifStmt->elseBody.empty()) {
                if (ifStmt->elseBody.size() != 1) return false;
                auto* elseRet = llvm::dyn_cast<ReturnStmt>(ifStmt->elseBody[0]);
                if (!elseRet || !elseRet->value) return false;
            }
            continue;
        }
        if (auto* exprStmt = llvm::dyn_cast<ExprStmt>(stmt)) {
            if (ret) return false;
            auto* assign = llvm::dyn_cast<BinaryExpr>(exprStmt->expr);
            if (!assign || assign->op != Token::Assignment) return false;
            if (!llvm::isa<VarExpr>(assign->getLHS())) return false;
            continue;
        }
        if (auto* forStmt = llvm::dyn_cast<ForStmt>(stmt)) {
            if (forStmt->variable != nullptr || !forStmt->increments.empty() || !forStmt->condition) return false;
            if (ret) return false;
            if (forStmt->body.empty()) return false;
            for (Stmt* bodyStmt : forStmt->body) {
                if (!llvm::isa<ExprStmt>(bodyStmt)) return false;
            }
            continue;
        }
        if (auto* r = llvm::dyn_cast<ReturnStmt>(stmt)) {
            if (ret || !r->value) return false;
            ret = r;
            continue;
        }
        return false;
    }
    if (!ret) return false;

    if (!comptimeCheckingFunctions.insert(&callee).second) return true;
    struct CheckScope {
        const FunctionDecl* callee;
        const llvm::SmallVectorImpl<llvm::StringRef>* savedLocals;
        ~CheckScope() {
            comptimeCheckingFunctions.erase(callee);
            comptimeVisibleLocals = savedLocals;
        }
    } scope{&callee, comptimeVisibleLocals};

    // Walk again, checking each initializer against the locals declared before
    // it, then the return expression against all of them. Skipping this lets an
    // unsupported initializer through the gate and crashes at evaluation time.
    llvm::SmallVector<llvm::StringRef, 8> visible;
    comptimeVisibleLocals = &visible;
    for (Stmt* stmt : *callee.body) {
        if (auto* varStmt = llvm::dyn_cast<VarStmt>(stmt)) {
            for (const VarDecl* decl : varStmt->decls) {
                if (!comptimeExprSupported(*decl->initializer, callee)) return false;
                visible.push_back(decl->getName());
            }
        } else if (auto* ifStmt = llvm::dyn_cast<IfStmt>(stmt)) {
            if (!comptimeConditionSupported(*ifStmt->condition, callee)) return false;
            auto* thenRet = llvm::cast<ReturnStmt>(ifStmt->thenBody[0]);
            if (!comptimeExprSupported(*thenRet->value, callee)) return false;
            if (!ifStmt->elseBody.empty()) {
                auto* elseRet = llvm::cast<ReturnStmt>(ifStmt->elseBody[0]);
                if (!comptimeExprSupported(*elseRet->value, callee)) return false;
            }
        } else if (auto* exprStmt = llvm::dyn_cast<ExprStmt>(stmt)) {
            auto* assign = llvm::cast<BinaryExpr>(exprStmt->expr);
            if (!comptimeExprSupported(assign->getRHS(), callee)) return false;
        } else if (auto* forStmt = llvm::dyn_cast<ForStmt>(stmt)) {
            if (!comptimeConditionSupported(*forStmt->condition, callee)) return false;
            for (Stmt* bodyStmt : forStmt->body) {
                auto* bodyExpr = llvm::cast<ExprStmt>(bodyStmt);
                auto* assign = llvm::cast<BinaryExpr>(bodyExpr->expr);
                if (!comptimeExprSupported(assign->getRHS(), callee)) return false;
            }
        }
    }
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
    if (!callee->body || callee->body->empty()) return false;

    llvm::SmallVector<llvm::APSInt, 4> argValues;
    for (const auto& arg : call.args) {
        if (!arg.value || !arg.value->isFoldableIntConstant()) return false;
        argValues.push_back(arg.value->getConstantIntegerValue());
    }
    return comptimeBodyHasZeroDivisor(*callee, argValues);
}

std::optional<llvm::APSInt> lookupComptimeParam(llvm::StringRef name) {
    if (comptimeActiveLocals) {
        std::optional<llvm::APSInt> result;
        for (const auto& entry : *comptimeActiveLocals) {
            if (entry.first == name) result = entry.second;
        }
        if (result) return result;
    }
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
    if (auto* param = llvm::dyn_cast<ParamDecl>(&decl)) {
        return lookupComptimeParam(llvm::StringRef(param->getName()));
    }
    if (auto* var = llvm::dyn_cast<VarDecl>(&decl)) {
        return lookupComptimeParam(llvm::StringRef(var->getName()));
    }
    return std::nullopt;
}

std::optional<llvm::APSInt> evaluateCall(const FunctionDecl& callee,
                                         llvm::ArrayRef<llvm::APSInt> args) {
    if (!isComptimeBodySupported(callee)) return std::nullopt;

    // Recursion guard: const N = f(); comptime int f() { return N; }
    if (!comptimeActiveFunctions.insert(&callee).second) return std::nullopt;

    ComptimeLocals locals;
    struct BindScope {
        const FunctionDecl* savedCallee;
        llvm::ArrayRef<llvm::APSInt> savedArgs;
        ComptimeLocals* savedLocals;
        const FunctionDecl* callee;
        ~BindScope() {
            comptimeActiveCallee = savedCallee;
            comptimeActiveArgs = savedArgs;
            comptimeActiveLocals = savedLocals;
            comptimeActiveFunctions.erase(callee);
        }
    } scope{comptimeActiveCallee, comptimeActiveArgs, comptimeActiveLocals, &callee};

    comptimeActiveCallee = &callee;
    comptimeActiveArgs = args;
    comptimeActiveLocals = &locals;

    // Straight-line execution: bind each local from its initializer, then fold
    // the trailing return. Locals are immutable here, so no loop is needed.
    for (Stmt* stmt : *callee.body) {
        if (auto* varStmt = llvm::dyn_cast<VarStmt>(stmt)) {
            for (const VarDecl* decl : varStmt->decls) {
                if (!decl->initializer) return std::nullopt;
                if (hasZeroDivisor(*decl->initializer)) return std::nullopt;
                locals.emplace_back(decl->getName(),
                                    decl->initializer->getConstantIntegerValue());
            }
            continue;
        }
        if (auto* ifStmt = llvm::dyn_cast<IfStmt>(stmt)) {
            bool cond = ifStmt->condition->getConstantBoolValue();
            if (!cond && ifStmt->elseBody.empty()) continue;
            auto* branchRet = llvm::cast<ReturnStmt>(cond ? ifStmt->thenBody[0] : ifStmt->elseBody[0]);
            if (!branchRet->value) return std::nullopt;
            if (hasZeroDivisor(*branchRet->value)) return std::nullopt;
            return branchRet->value->getConstantIntegerValue();
        }
        if (auto* exprStmt = llvm::dyn_cast<ExprStmt>(stmt)) {
            auto* assign = llvm::cast<BinaryExpr>(exprStmt->expr);
            if (hasZeroDivisor(assign->getRHS())) return std::nullopt;
            auto value = assign->getRHS().getConstantIntegerValue();
            auto& lhs = llvm::cast<VarExpr>(assign->getLHS());
            locals.emplace_back(lhs.identifier, value);
            continue;
        }
        if (auto* forStmt = llvm::dyn_cast<ForStmt>(stmt)) {
            while (forStmt->condition->getConstantBoolValue()) {
                for (Stmt* bodyStmt : forStmt->body) {
                    auto* bodyExpr = llvm::cast<ExprStmt>(bodyStmt);
                    auto* assign = llvm::cast<BinaryExpr>(bodyExpr->expr);
                    if (hasZeroDivisor(assign->getRHS())) return std::nullopt;
                    auto value = assign->getRHS().getConstantIntegerValue();
                    auto& lhs = llvm::cast<VarExpr>(assign->getLHS());
                    locals.emplace_back(lhs.identifier, value);
                }
            }
            continue;
        }
        if (auto* ret = llvm::dyn_cast<ReturnStmt>(stmt)) {
            if (!ret->value) return std::nullopt;
            if (hasZeroDivisor(*ret->value)) return std::nullopt;
            return ret->value->getConstantIntegerValue();
        }
        return std::nullopt;
    }
    return std::nullopt;
}

} // namespace cx
