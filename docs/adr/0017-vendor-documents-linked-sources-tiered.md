# 0017. Vendor documents are linked, not redistributed; secondary sources tiered

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

Much of what is known about this module comes from vendor material and the
community. The Inno-Maker manual [R5] is vendor copyright. Early bring-up
guides and a register stub in this repo contradicted the hardware (wrong CSI
ports, reset GPIO, header name, INCK, VMAX/HMAX addresses) and were removed.
Forum
posts and third-party repos ([R11]-[R13], [R17], [R18], [R20]-[R25]) are
useful but not authoritative.

## Decision

- Vendor documents are linked, never committed: `docs/*.pdf` is
  git-ignored, and `docs/innomaker_review.md` and the Resources list link to
  the vendor's repository.
- The README's [Resources](../../README.md#resources) list gives every source
  an id `[Rn]` and says what was taken from it. Primary sources (code,
  specifications, vendor files) come first; forum and third-party reports
  are secondary and are only used where a primary source or our own
  measurement agrees.
- Community drivers [R23]-[R25] are consulted for values and findings; no
  code is taken from them.
- Every learning is tagged `[verified]`, `[observed]`, `[upstream]` or
  `[open]`, dated, and corrected or struck through rather than silently
  deleted.

## Consequences

- The repo can be public without redistributing copyrighted material;
  readers fetch the manual from the vendor.
- Links can break or change under us; the review records the version read
  (V2.0.2, 2026-02-04).
- Claims are traceable to a source or a measurement, at the cost of
  citation upkeep.

## Evidence

- Commits `ac7734d` (vendor review; PDFs git-ignored), `67171bb` (Resources
  list, misleading docs removed).
- [`docs/innomaker_review.md`](../innomaker_review.md),
  [`.gitignore`](../../.gitignore),
  [learnings tags](../learnings.md).
