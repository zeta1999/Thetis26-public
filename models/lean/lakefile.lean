import Lake
open Lake DSL

package thetis where
  leanOptions := #[
    ⟨`autoImplicit, false⟩
  ]

@[default_target]
lean_lib Thetis where
  srcDir := "Thetis"
