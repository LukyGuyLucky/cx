#pragma once

#include "llvm/ADT/APSInt.h"
#include "llvm/ADT/ArrayRef.h"
#include <optional>

namespace cx {

struct FunctionDecl;
struct Expr;
struct Decl;

/// Whether \p expr is a call evaluable at compile time.
/// Precise: returning true guarantees evaluateCall() succeeds.
bool isComptimeCall(const Expr& expr);

/// Evaluate a call to \p callee. Returns nullopt if the body is outside
/// the supported subset (currently: a single `return <int expr>` whose
/// operands are literals, this function's parameters, and supported
/// arithmetic).
std::optional<llvm::APSInt> evaluateCall(const FunctionDecl& callee,
                                         llvm::ArrayRef<llvm::APSInt> args);

/// If \p decl is a parameter of the function currently being evaluated at
/// compile time, returns its bound argument. Constant folding calls this to
/// treat parameters as constants inside a comptime call.
std::optional<llvm::APSInt> lookupComptimeParam(const Decl& decl);

/// Whether \p callee's body is inside the subset the interpreter handles.
/// Pure AST shape check; does not look at any evaluation state.
bool isComptimeBodySupported(const FunctionDecl& callee);

} // namespace cx