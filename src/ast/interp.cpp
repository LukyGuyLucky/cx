#include "interp.h"

#include "decl.h"
#include "expr.h"
#include "stmt.h"
#pragma warning(push, 0)
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/Support/Casting.h>
#pragma warning(pop)

namespace cx {

namespace {

// Under unity builds anonymous-namespace symbols are visible across the whole
// translation unit, so names carry a prefix to avoid collisions.
thread_local llvm::SmallPtrSet<const FunctionDecl*, 8> comptimeActiveFunctions;

bool comptimeBodyShapeSupported(const FunctionDecl& callee) {
    if (!callee.body || callee.body->size() != 1) return false;
    auto* ret = llvm::dyn_cast<ReturnStmt>(callee.body->front());
    return ret && ret->value && ret->value->isFoldableIntConstant();
}

} // namespace

bool isComptimeCall(const Expr& expr) {
    if (expr.kind != ExprKind::CallExpr) return false;
    const auto& call = llvm::cast<CallExpr>(expr);
    if (call.isMethodCall()) return false;

    auto* callee = llvm::dyn_cast_or_null<FunctionDecl>(call.calleeDecl);
    if (!callee) return false;

    // Mutual recursion guard: fn a(){return b();} fn b(){return a();}
    if (!comptimeActiveFunctions.insert(callee).second) return false;
    bool ok = comptimeBodyShapeSupported(*callee);
    comptimeActiveFunctions.erase(callee);
    return ok;
}

std::optional<llvm::APSInt> evaluateCall(const FunctionDecl& callee,
                                         llvm::ArrayRef<llvm::APSInt> args) {
    (void)args;  // Parameter binding arrives in step 1b.
    if (!comptimeBodyShapeSupported(callee)) return std::nullopt;
    auto* ret = llvm::cast<ReturnStmt>(callee.body->front());
    return ret->value->getConstantIntegerValue();
}

} // namespace cx