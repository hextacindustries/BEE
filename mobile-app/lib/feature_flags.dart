/// Master switch for the persistence / "Shadow Detection" (CYT-lite) feature and the ambient
/// Find My readout. Off for the DEFCON launch build; flip to true to restore the SHADOW tab,
/// the Find My readout, and shadow alert delivery. Pair with re-registering mod_persist in the
/// firmware (firmware/src/core/registry.cpp).
/// See docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md
const bool kShadowEnabled = false;
