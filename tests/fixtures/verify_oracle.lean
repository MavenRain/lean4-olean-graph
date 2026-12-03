import Lean

open Lean

private def kindOf : ConstantInfo → String
  | .axiomInfo v  => let _ := v; "axiom"
  | .defnInfo v   => let _ := v; "definition"
  | .thmInfo v    => let _ := v; "theorem"
  | .opaqueInfo v => let _ := v; "opaque"
  | .quotInfo v   => let _ := v; "quot"
  | .inductInfo v => let _ := v; "inductive"
  | .ctorInfo v   => let _ := v; "constructor"
  | .recInfo v    => let _ := v; "recursor"

private def sortedStrs (arr : Array String) : Array String :=
  arr.qsort (· < ·)

private def exprConsts (e : Expr) : Array String :=
  sortedStrs (e.getUsedConstants.map (·.toString))

private def dumpModule (path : System.FilePath) : IO Json := do
  let mut parts : Array System.FilePath := #[path]
  let srv := path.addExtension "server"
  let priv := path.addExtension "private"
  if ← srv.pathExists then parts := parts.push srv
  if ← priv.pathExists then parts := parts.push priv
  let loaded ← readModuleDataParts parts
  let some (md, _) := loaded.back? | throw (IO.userError "empty module parts")
  let importsJson := md.imports.map fun imp =>
    Json.mkObj [
      ("module", toJson imp.module.toString),
      ("import_all", toJson imp.importAll),
      ("is_exported", toJson imp.isExported),
      ("is_meta", toJson imp.isMeta)
    ]
  let symsJson := md.constants.map fun ci =>
    let valRefs : Array String :=
      match ci.value? (allowOpaque := true) with
      | some v => exprConsts v
      | none => #[]
    Json.mkObj [
      ("name", toJson ci.name.toString),
      ("kind", toJson (kindOf ci)),
      ("level_params", toJson (ci.levelParams.map (·.toString))),
      ("type_refs", toJson (exprConsts ci.type)),
      ("value_refs", toJson valRefs)
    ]
  return Json.mkObj [
    ("is_module", toJson md.isModule),
    ("imports", Json.arr importsJson),
    ("symbols", Json.arr symsJson)
  ]

def main (args : List String) : IO Unit := do
  let mut out : Array Json := #[]
  for arg in args do
    out := out.push (← dumpModule arg)
  IO.println (Json.arr out).compress
