import GraphFixture.Base

noncomputable def legacyWrap (x : Nat) : Nat :=
  exposedAdd x (baseAxiom x)

def legacyQuot (x : Nat) : Quot (fun (a b : Nat) => a = b) :=
  Quot.mk _ x
