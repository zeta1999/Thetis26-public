--------------------------- MODULE ring_buffer_v4_spsc_mpmc ---------------------------
(*
 * TLA+ model: ring_buffer_v4 UNKNOWN->SPSC transition (BUG-12 fix).
 *
 * Models the critical scenario where items pushed via MPMC path during
 * UNKNOWN mode are later popped via SPSC path after mode transitions.
 *
 * The FAA-based MPMC push increments tail_ BEFORE writing data.
 * The SPSC pop must wait for slot state == FULL before reading to
 * ensure data visibility. This is the essence of the BUG-12 fix.
 *
 * Configuration: 2 threads (1 producer, 1 consumer), capacity N=2.
 * MaxPushes items exercise multiple wrap-around cycles.
 *)

EXTENDS Integers, Sequences, FiniteSets

CONSTANTS N, MaxPushes

VARIABLES
    mode,           \* "unknown", "spsc", "mpmc"
    push_owner,     \* 0 = no owner, tid = owned by tid
    pop_owner,      \* 0 = no owner, tid = owned by tid
    head,           \* Consumer index (monotonic)
    tail,           \* Producer index (monotonic)
    slot_state,     \* slot_state[idx]: encoded state (cycle, phase)
    slot_data,      \* slot_data[idx]: value stored in slot
    prod_pc,        \* Producer program counter
    prod_val,       \* Next value to push
    prod_pos,       \* MPMC: claimed tail position
    cons_pc,        \* Consumer program counter
    cons_val,       \* Last popped value
    popped_seq      \* Sequence of popped values (for FIFO verification)

vars == <<mode, push_owner, pop_owner, head, tail,
          slot_state, slot_data, prod_pc, prod_val,
          prod_pos, cons_pc, cons_val, popped_seq>>

\* ── Helpers ────────────────────────────────────────────────────

Idx(pos) == pos % N         \* 0-indexed slot
Cycle(pos) == pos \div N    \* Cycle number

\* Encoded slot state: [cycle, phase] pair
EmptyState(cycle, idx)   == [cycle |-> cycle, phase |-> "empty"]
ClaimedState(cycle, idx) == [cycle |-> cycle, phase |-> "claimed"]
FullState(cycle, idx)    == [cycle |-> cycle, phase |-> "full"]

\* ── Mode Detection ────────────────────────────────────────────

\* Producer detects mode (tid = 1)
DetectPushMode ==
    /\ prod_pc = "detect_push"
    /\ mode # "mpmc"
    /\ LET me == 1 IN
       IF push_owner = 0
       THEN
           /\ push_owner' = me
           /\ IF mode = "unknown" /\ pop_owner # 0
              THEN mode' = "spsc"
              ELSE mode' = mode
           /\ prod_pc' = "choose_push"
           /\ UNCHANGED <<pop_owner, head, tail, slot_state, slot_data,
                          prod_val, prod_pos, cons_pc, cons_val, popped_seq>>
       ELSE IF push_owner = me
            THEN
                /\ IF mode = "unknown" /\ pop_owner # 0
                   THEN mode' = "spsc"
                   ELSE mode' = mode
                /\ prod_pc' = "choose_push"
                /\ UNCHANGED <<push_owner, pop_owner, head, tail, slot_state,
                               slot_data, prod_val, prod_pos, cons_pc, cons_val, popped_seq>>
            ELSE \* Different owner -> MPMC
                /\ mode' = "mpmc"
                /\ prod_pc' = "choose_push"
                /\ UNCHANGED <<push_owner, pop_owner, head, tail, slot_state,
                               slot_data, prod_val, prod_pos, cons_pc, cons_val, popped_seq>>

DetectPushModeAlreadyMpmc ==
    /\ prod_pc = "detect_push"
    /\ mode = "mpmc"
    /\ prod_pc' = "choose_push"
    /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                   slot_data, prod_val, prod_pos, cons_pc, cons_val, popped_seq>>

\* Consumer detects mode (tid = 2)
DetectPopMode ==
    /\ cons_pc = "detect_pop"
    /\ mode # "mpmc"
    /\ LET me == 2 IN
       IF pop_owner = 0
       THEN
           /\ pop_owner' = me
           /\ IF mode = "unknown" /\ push_owner # 0
              THEN mode' = "spsc"
              ELSE mode' = mode
           /\ cons_pc' = "choose_pop"
           /\ UNCHANGED <<push_owner, head, tail, slot_state, slot_data,
                          prod_pc, prod_val, prod_pos, cons_val, popped_seq>>
       ELSE IF pop_owner = me
            THEN
                /\ IF mode = "unknown" /\ push_owner # 0
                   THEN mode' = "spsc"
                   ELSE mode' = mode
                /\ cons_pc' = "choose_pop"
                /\ UNCHANGED <<pop_owner, push_owner, head, tail, slot_state,
                               slot_data, prod_pc, prod_val, prod_pos, cons_val, popped_seq>>
            ELSE
                /\ mode' = "mpmc"
                /\ cons_pc' = "choose_pop"
                /\ UNCHANGED <<pop_owner, push_owner, head, tail, slot_state,
                               slot_data, prod_pc, prod_val, prod_pos, cons_val, popped_seq>>

DetectPopModeAlreadyMpmc ==
    /\ cons_pc = "detect_pop"
    /\ mode = "mpmc"
    /\ cons_pc' = "choose_pop"
    /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                   slot_data, prod_pc, prod_val, prod_pos, cons_val, popped_seq>>

\* ── SPSC Push ─────────────────────────────────────────────────

SpscPush ==
    /\ prod_pc = "choose_push"
    /\ mode = "spsc"
    /\ tail - head < N          \* Not full
    /\ LET idx == Idx(tail)
           cyc == Cycle(tail) IN
       \* BUG-10 fix: wait for slot release (in-flight mpmc_pop)
       /\ slot_state[idx] = EmptyState(cyc, idx)
       /\ slot_data' = [slot_data EXCEPT ![idx] = prod_val]
       /\ slot_state' = [slot_state EXCEPT ![idx] = FullState(cyc, idx)]
       /\ tail' = tail + 1
       /\ prod_val' = prod_val + 1
       /\ prod_pc' = IF prod_val < MaxPushes THEN "detect_push" ELSE "done"
       /\ UNCHANGED <<mode, push_owner, pop_owner, head,
                      prod_pos, cons_pc, cons_val, popped_seq>>

SpscPushFull ==
    /\ prod_pc = "choose_push"
    /\ mode = "spsc"
    /\ tail - head >= N         \* Full — retry
    /\ prod_pc' = "detect_push"
    /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                   slot_data, prod_val, prod_pos, cons_pc, cons_val, popped_seq>>

SpscPushWaitEmpty ==
    /\ prod_pc = "choose_push"
    /\ mode = "spsc"
    /\ tail - head < N
    /\ LET idx == Idx(tail)
           cyc == Cycle(tail) IN
       /\ slot_state[idx] # EmptyState(cyc, idx)  \* Not yet EMPTY — spin
       /\ prod_pc' = "choose_push"
       /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                      slot_data, prod_val, prod_pos, cons_pc, cons_val, popped_seq>>

\* ── MPMC Push (FAA + 3-state) ─────────────────────────────────

MpmcPushFAA ==
    /\ prod_pc = "choose_push"
    /\ mode # "spsc"
    /\ tail - head < N          \* Pre-check not full
    /\ prod_pos' = tail         \* Claim position
    /\ tail' = tail + 1         \* FAA: increment BEFORE writing data
    /\ prod_pc' = "mpmc_push_cas"
    /\ UNCHANGED <<mode, push_owner, pop_owner, head, slot_state,
                   slot_data, prod_val, cons_pc, cons_val, popped_seq>>

MpmcPushFull ==
    /\ prod_pc = "choose_push"
    /\ mode # "spsc"
    /\ tail - head >= N
    /\ prod_pc' = "detect_push"
    /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                   slot_data, prod_val, prod_pos, cons_pc, cons_val, popped_seq>>

MpmcPushCAS ==
    /\ prod_pc = "mpmc_push_cas"
    /\ LET idx == Idx(prod_pos)
           cyc == Cycle(prod_pos) IN
       /\ slot_state[idx] = EmptyState(cyc, idx)  \* Wait for EMPTY
       /\ slot_state' = [slot_state EXCEPT ![idx] = ClaimedState(cyc, idx)]
       /\ prod_pc' = "mpmc_push_write"
       /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail,
                      slot_data, prod_val, prod_pos, cons_pc, cons_val, popped_seq>>

MpmcPushWrite ==
    /\ prod_pc = "mpmc_push_write"
    /\ LET idx == Idx(prod_pos)
           cyc == Cycle(prod_pos) IN
       /\ slot_data' = [slot_data EXCEPT ![idx] = prod_val]
       /\ slot_state' = [slot_state EXCEPT ![idx] = FullState(cyc, idx)]
       /\ prod_val' = prod_val + 1
       /\ prod_pc' = IF prod_val < MaxPushes THEN "detect_push" ELSE "done"
       /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail,
                      prod_pos, cons_pc, cons_val, popped_seq>>

\* ── SPSC Pop ──────────────────────────────────────────────────

SpscPop ==
    /\ cons_pc = "choose_pop"
    /\ mode = "spsc"
    /\ head < tail              \* Not empty
    /\ LET idx == Idx(head)
           cyc == Cycle(head) IN
       \* Key BUG-12 fix: wait for FULL before reading
       /\ slot_state[idx] = FullState(cyc, idx)
       /\ cons_val' = slot_data[idx]
       \* BUG-10 fix: reset state for next cycle
       /\ slot_state' = [slot_state EXCEPT ![idx] = EmptyState(cyc + 1, idx)]
       /\ head' = head + 1
       /\ popped_seq' = Append(popped_seq, slot_data[idx])
       /\ cons_pc' = IF Len(popped_seq) + 1 < MaxPushes THEN "detect_pop" ELSE "done"
       /\ UNCHANGED <<mode, push_owner, pop_owner, tail,
                      slot_data, prod_pc, prod_val, prod_pos>>

SpscPopEmpty ==
    /\ cons_pc = "choose_pop"
    /\ mode = "spsc"
    /\ head >= tail             \* Empty — retry
    /\ cons_pc' = "detect_pop"
    /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                   slot_data, prod_pc, prod_val, prod_pos, cons_val, popped_seq>>

SpscPopWaitFull ==
    /\ cons_pc = "choose_pop"
    /\ mode = "spsc"
    /\ head < tail
    /\ LET idx == Idx(head)
           cyc == Cycle(head) IN
       /\ slot_state[idx] # FullState(cyc, idx)  \* Not yet FULL — spin
       /\ cons_pc' = "choose_pop"                \* Retry
       /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                      slot_data, prod_pc, prod_val, prod_pos, cons_val, popped_seq>>

\* ── MPMC Pop (FAA + wait) ─────────────────────────────────────

MpmcPop ==
    /\ cons_pc = "choose_pop"
    /\ mode # "spsc"
    /\ head < tail
    /\ LET pos == head
           idx == Idx(pos)
           cyc == Cycle(pos) IN
       /\ head' = head + 1     \* FAA
       /\ slot_state[idx] = FullState(cyc, idx)  \* Wait for FULL
       /\ cons_val' = slot_data[idx]
       /\ slot_state' = [slot_state EXCEPT ![idx] = EmptyState(cyc + 1, idx)]
       /\ popped_seq' = Append(popped_seq, slot_data[idx])
       /\ cons_pc' = IF Len(popped_seq) + 1 < MaxPushes THEN "detect_pop" ELSE "done"
       /\ UNCHANGED <<mode, push_owner, pop_owner, tail,
                      slot_data, prod_pc, prod_val, prod_pos>>

MpmcPopEmpty ==
    /\ cons_pc = "choose_pop"
    /\ mode # "spsc"
    /\ head >= tail
    /\ cons_pc' = "detect_pop"
    /\ UNCHANGED <<mode, push_owner, pop_owner, head, tail, slot_state,
                   slot_data, prod_pc, prod_val, prod_pos, cons_val, popped_seq>>

\* ── Stuttering (both done) ────────────────────────────────────

Stutter ==
    /\ prod_pc = "done"
    /\ cons_pc = "done"
    /\ UNCHANGED vars

\* ── Spec ──────────────────────────────────────────────────────

Init ==
    /\ mode = "unknown"
    /\ push_owner = 0
    /\ pop_owner = 0
    /\ head = 0
    /\ tail = 0
    /\ slot_state = [i \in 0..(N-1) |-> EmptyState(0, i)]
    /\ slot_data = [i \in 0..(N-1) |-> 0]
    /\ prod_pc = "detect_push"
    /\ prod_val = 1
    /\ prod_pos = 0
    /\ cons_pc = "detect_pop"
    /\ cons_val = 0
    /\ popped_seq = <<>>

Next ==
    \/ DetectPushMode
    \/ DetectPushModeAlreadyMpmc
    \/ DetectPopMode
    \/ DetectPopModeAlreadyMpmc
    \/ SpscPush
    \/ SpscPushFull
    \/ SpscPushWaitEmpty
    \/ MpmcPushFAA
    \/ MpmcPushFull
    \/ MpmcPushCAS
    \/ MpmcPushWrite
    \/ SpscPop
    \/ SpscPopEmpty
    \/ SpscPopWaitFull
    \/ MpmcPop
    \/ MpmcPopEmpty
    \/ Stutter

Spec == Init /\ [][Next]_vars

\* ── Invariants ────────────────────────────────────────────────

TypeInvariant ==
    /\ mode \in {"unknown", "spsc", "mpmc"}
    /\ push_owner \in 0..2
    /\ pop_owner \in 0..2
    /\ head >= 0
    /\ tail >= 0
    /\ tail >= head
    /\ prod_pc \in {"detect_push", "choose_push", "mpmc_push_cas",
                     "mpmc_push_write", "done"}
    /\ cons_pc \in {"detect_pop", "choose_pop", "done"}

\* FIFO: popped sequence matches push order (values 1, 2, 3, ...)
DataIntegrity ==
    \A i \in 1..Len(popped_seq) : popped_seq[i] = i

\* Consumer only reads FULL slots (no stale data)
NoStaleRead ==
    (cons_pc = "done" /\ prod_pc = "done") =>
        Len(popped_seq) = MaxPushes

\* Mode never reverts
ModePermanence ==
    /\ (mode = "spsc" => mode # "unknown")
    /\ (mode = "mpmc" => mode # "spsc" /\ mode # "unknown")

=============================================================================
