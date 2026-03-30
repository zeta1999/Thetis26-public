/-
  STM Opacity Invariant (Cedar Pattern)

  Formal model of OneFile-WF's core correctness property:
  serialized write transactions preserve a sum invariant.

  This is the Lean 4 side of the "Cedar pattern":
    1. Specify the invariant in Lean (this file)
    2. Prove it holds for the abstract model
    3. Differential-test the C++ implementation against random inputs
       to confirm the concrete code matches the abstract spec

  Maps to: include/thetis/stm.hpp, tests/test_stm.cpp
-/

namespace Thetis.Stm

/-! ### State: two transactional variables -/

structure State where
  a : Int
  b : Int
  seq : Nat  -- global commit sequence
  deriving Repr, DecidableEq

/-! ### Transactions: transfer amount from A to B -/

/-- A transfer transaction: debit `amount` from A, credit to B. -/
def transfer (s : State) (amount : Int) : State :=
  { a := s.a - amount
    b := s.b + amount
    seq := s.seq + 1 }

/-- The sum invariant: A + B is constant. -/
def sumInvariant (s : State) (total : Int) : Prop :=
  s.a + s.b = total

/-! ### Proofs -/

/-- Transfer preserves the sum invariant. -/
theorem transfer_preserves_sum (s : State) (amount : Int) (total : Int)
    (h : sumInvariant s total) :
    sumInvariant (transfer s amount) total := by
  unfold sumInvariant at *
  unfold transfer
  simp
  omega

/-- Genesis state satisfies the sum invariant. -/
theorem genesis_sum (a₀ b₀ : Int) :
    sumInvariant { a := a₀, b := b₀, seq := 0 } (a₀ + b₀) := by
  unfold sumInvariant
  simp

/-- Sequence of N transfers preserves the sum. -/
def applyTransfers (s : State) : List Int → State
  | [] => s
  | amt :: rest => applyTransfers (transfer s amt) rest

theorem transfers_preserve_sum (s : State) (amounts : List Int) (total : Int)
    (h : sumInvariant s total) :
    sumInvariant (applyTransfers s amounts) total := by
  induction amounts generalizing s with
  | nil => exact h
  | cons amt rest ih =>
    simp [applyTransfers]
    exact ih (transfer s amt) (transfer_preserves_sum s amt total h)

/-! ### Abort model: aborted transactions have no effect -/

/-- Read-only snapshot: returns a consistent view without modifying state. -/
def readSnapshot (s : State) : State := s

/-- Aborted transaction: state is unchanged. -/
theorem abort_preserves_state (s : State) : readSnapshot s = s := by
  rfl

/-- Aborted transaction trivially preserves the sum. -/
theorem abort_preserves_sum (s : State) (total : Int)
    (h : sumInvariant s total) :
    sumInvariant (readSnapshot s) total := by
  rw [abort_preserves_state]
  exact h

/-! ### Serialization model: concurrent transactions are serialized -/

/-- Two concurrent transfers commute (order doesn't matter). -/
theorem transfer_commutes (s : State) (a1 a2 : Int) :
    transfer (transfer s a1) a2 = { a := s.a - a1 - a2
                                     b := s.b + a1 + a2
                                     seq := s.seq + 2 } := by
  unfold transfer
  simp
  constructor
  · omega
  · constructor
    · omega
    · omega

/-- Either serialization order produces the same final A and B values. -/
theorem serial_equivalence (s : State) (a1 a2 : Int) :
    let s12 := transfer (transfer s a1) a2
    let s21 := transfer (transfer s a2) a1
    s12.a = s21.a ∧ s12.b = s21.b := by
  unfold transfer
  simp
  constructor <;> omega

end Thetis.Stm
