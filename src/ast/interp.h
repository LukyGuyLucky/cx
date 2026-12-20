#pragma once

#include "llvm/ADT/APSInt.h"
#include "llvm/ADT/ArrayRef.h"
#include <optional>

namespace cx {

struct FunctionDecl;
struct Expr;

/// Whether \p expr is a call evaluable at compile time.
/// Precise: returning true guarantees evaluateCall() succeeds.
bool isComptimeCall(const Expr& expr);

/// Evaluate a call to \p callee. Returns nullopt if the body is outside
/// the supported subset (currently: a single `return <int expr>`).
std::optional<llvm::APSInt> evaluateCall(const FunctionDecl& callee,
                                         llvm::ArrayRef<llvm::APSInt> args);

} // namespace cx