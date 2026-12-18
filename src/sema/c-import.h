#pragma once

namespace llvm {
class StringRef;
} // namespace llvm

namespace cx {

struct ImportDecl;
struct SourceFile;
struct Location;
struct CompileOptions;
struct Typechecker;
struct Module;

/// Returns true if the header was found and successfully imported.
bool importCHeader(SourceFile& importer, ImportDecl& importDecl, Typechecker& typechecker);

/// Collects the function-like macros of a C header into `module`, so the parser
/// can expand them. Runs before typechecking, when no Typechecker exists yet,
/// and therefore imports nothing but macros. Failures are silent: the real
/// import reports them later.
void collectCHeaderMacros(llvm::StringRef importerPath, llvm::StringRef headerName, const CompileOptions& options, Module& module);

/// Resets synthesized C type names so a repeated compilation in the same
/// process names them identically.
void resetCImportState();

} // namespace cx
