# Design System

Canonical source of truth for design invariants and token policy for the Slidal Slint UI.

## Hierarchy

1. **This file** (`DESIGN.md`) — rules, invariants, token policy. What categories exist, when to add a token, what is exempt.
2. **`ui/theme.slint`** — token values. The numbers are authoritative here, not duplicated in this doc.
3. **`slint-design` skill** — Slint-specific implementation how-to. Defers to both above for rules and values.

These three must not restate the same rules. If a rule lives here, the skill references it. If a value lives in `theme.slint`, this doc names the category, not the number.

## Grid and Geometry

- **8px** governs layout geometry: containers, spacing, control/icon/cover dimensions. Multiples of 8.
- **4px** governs micro-details: `spacing-xs`, badges, slider knobs, scrollbar thumbs, fine offsets. Multiples of 4.
- **Typography and radii are not grid-constrained.** Typography follows readable type scales and natural text metrics. Radii use a consistent, even-numbered scale.
- Integer logical pixels only. No sub-pixels (no `10.5px`).
- Container dictates available space. Children must respect parent constraints without compromising minimum usable sizes, readable text, or accessible interaction targets.

## Token Rules

- Never hardcode a value that duplicates an existing `Theme.*` token.
- Add tokens centrally to `ui/theme.slint` when the system lacks a value. Never scatter one-off literals.
- Prefer semantic tokens (`Theme.text-primary`, `Theme.hover-bg`) over raw values.
- Fix the underlying layout or token inconsistency rather than adding one-off overrides.

## Surface Elevation

The surface tokens form a ladder: `app-bg` → `page-bg` → `page-bg-raised` → `panel-bg` → `card-bg`. Each step exists to sit on the step below it.

- **A control surface rests one step above its host.** Inputs, secondary buttons, and pill toggles inherit this from the shared primitives (`InputField`, `ActionButton`); do not rest a control on the same token as its surrounding panel.
- **Control surfaces stroke with `border`, never `border-subtle`.** `border-subtle` only separates surfaces one step apart from below (e.g. the dialog footer plate divider); it is invisible against same-or-raised surfaces.
- The interaction ladder stays monotonic: rest = `card-bg`, hover = `hover-bg`, pressed/active = `selected-bg`, keyboard focus = `accent` stroke.
- Dialog panels use `panel-bg` (the most elevated surface while floating); content inside them therefore uses `card-bg` controls.

## Icon Paths

- **All SVG path data lives in `ui/icons.slint`, exported via the `Icons` global.** Never inline path data (`"M2 4.5V6H..."`) in a component, a `private property`, or a `commands:`/`icon-commands:` binding. Components reference `Icons.<name>` only.
- Adding a new icon means adding an `out property <string>` to `Icons` and giving it a kebab-case name. No other site may carry raw path literals.

## Token Categories

Defined in `ui/theme.slint`:

- **Colors** — surfaces, interaction, borders, text, accent, status, effects. Semantic by role.
- **Spacing** — `spacing-xs` through `spacing-xl`. 4px/8px/16px/24px/32px.
- **Radii** — `radius-s` through `radius-xl`. Even-numbered values; not grid-constrained.
- **Typography** — sizes, weights, font families. Not grid-constrained.
- **Control sizes** — `control-sm` through `control-xl`. 8px grid.
- **Icon sizes** — `icon-sm` through `icon-xl`. 8px grid.
- **Cover sizes** — `cover-xs` through `cover-2xl`. 8px grid, except `cover-xs` (28px), which is a 4px-multiple exception documented below.
- **Layout dimensions** — `card-width`, `sidebar-width`, `menu-width`, `popup-width`, `dialog-wide-width`, `compact-width-threshold`.
- **Elevation** — `elevation-sm/md/lg` blur and offset-y pairs. Paired with `shadow-color`.
- **Opacity** — `opacity-disabled`, `opacity-dim`, `opacity-panel`, `opacity-tint`, `opacity-tint-hover`, `opacity-tint-rest`.
- **Motion** — `duration-fast/normal/slow`, `duration-dialog-fade/exit/enter` (WinUI ContentDialog parity). The dialog deceleration curve is animation math, exempt as a raw literal in `dialog-shell.slint`. Page entrance adds `page-enter-offset` (travel distance for refresh and slide variants, 8px grid — a motion metric, not layout spacing), `page-drill-scale` (drill start scale, 0.94, direction from WinUI `DrillInNavigationTransitionInfo`), and `reduce-motion` (gates `enabled:` on entrance `animate` blocks; plumbing for user settings is pending reduced-motion work). The page entrance curve is animation math, exempt as a raw literal in `page-surface.slint`.

## Raw-Literal Exceptions

These stay raw. A token would add indirection and buy nothing.

- `border-width: 1px` — single constant value, zero variation across all sites. The same constant covers 1px separator rules (e.g. the `DialogFooter` plate divider).
- `cover-xs: 28px` — 4px-multiple exception to the 8px cover grid. The compact sidebar row (48×48 inner-box) needs ~10px air each side of the cover for the album art to read as floating rather than crammed; 24px (`cover-sm`-1 step) reads too small at that density, 32px (`cover-sm`) leaves only 4px air and reproduces the original problem. 28px is the only value that satisfies both the optical requirement and the 4px sub-grid. Do not replicate this exception pattern elsewhere without amending this section.
- `sidebar-compact-row: 36px` — 4px-multiple exception to the 8px control grid. The compact sidebar reserves 12px for the always-visible scrollbar (8px) plus spacing (4px), so the collection rows' usable width is 36px. The row height matches that width to keep playlist/folder thumbnails square. 32px (`control-md`) would make the cover too small and mismatch the 36px width; 40px (`control-lg`) reintroduces the non-square ratio. Do not replicate this exception pattern elsewhere without amending this section.
- Text clamp heights.
- Dedicated scrollbar rails.
- Animation math formulas (`card-shelf.slint` shimmer, `login-overlay` opacity transition).

All other recurring design values must use existing tokens or receive new tokens where appropriate. Any deliberate exception to the token or grid policy must be documented and honored by the linter.

## Required Future Work

Tracked here, not in this doc's scope:

- **Reduced-motion** — no `prefers-reduced-motion` handling exists. All `animate {}` blocks are unconditional. Required accessibility work.
- **Focus-ring primitive** — the `has-focus` border pattern is hand-rolled across ~12 components. Extract a shared focusable-container primitive.
- **Button loading/error states** — `ActionButton` and `IconButton` have no loading or error state. Implement where applicable.