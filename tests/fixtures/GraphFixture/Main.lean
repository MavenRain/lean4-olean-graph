module

public import GraphFixture.Base

public section

@[expose] def projectSecond (p : Pair Nat Nat) : Nat :=
  p.snd

@[expose] def higherOrderCall (xs : List Nat) : List Nat :=
  List.map Nat.succ xs

@[expose] def zeroArityEval : Nat :=
  opaqueConst

@[expose] def letAndLambda (x : Nat) : Nat :=
  let f : Nat → Nat := fun y : Nat => exposedAdd y x
  f (hiddenBody x)

mutual
  @[expose] def mutualA : Nat → Nat
    | 0 => 0
    | n + 1 => mutualB n

  @[expose] def mutualB : Nat → Nat
    | 0 => 1
    | n + 1 => mutualA n
end

theorem usesBaseThm (n : Nat) : Nat.add n 0 = n :=
  add_zero_thm n

end
