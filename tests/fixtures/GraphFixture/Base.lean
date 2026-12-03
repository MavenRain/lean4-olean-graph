module

public section

axiom baseAxiom : Nat → Nat

structure Pair (α : Type u) (β : Type v) where
  fst : α
  snd : β

inductive Tree (α : Type u) where
  | leaf : α → Tree α
  | branch : Tree α → Tree α → Tree α

mutual
  inductive Even : Nat → Prop where
    | zero : Even 0
    | succ : (n : Nat) → Odd n → Even (n + 1)

  inductive Odd : Nat → Prop where
    | succ : (n : Nat) → Even n → Odd (n + 1)
end

inductive WideTree where
  | leaf : WideTree
  | branch : (Nat → WideTree) → WideTree

@[expose] def exposedAdd (x y : Nat) : Nat :=
  Nat.add x y

def hiddenBody (x : Nat) : Nat :=
  exposedAdd x 1

private def secretHelper (x : Nat) : Nat :=
  Nat.mul x 2

def useSecret (x : Nat) : Nat :=
  secretHelper x

abbrev FastAlias (α : Type u) := Pair α α

opaque opaqueConst : Nat := 42

partial def partialLoop (n : Nat) : Nat :=
  partialLoop n

theorem add_zero_thm (n : Nat) : Nat.add n 0 = n :=
  Nat.add_zero n

@[expose] def bigNatDef : Nat :=
  18446744073709551616000000000000

@[expose] def «weird name.with spaces» (p : Pair Nat Nat) : Nat :=
  p.fst

end
