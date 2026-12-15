# Deprecated / Archived Legacy Shell — WinUI 3 Codebase (`BUG-029`)

> **Status: DEPRECATED / ARCHIVED LEGACY CODEBASE**
>
> The shipping native player shell is [`../ui_gpui/`](../ui_gpui/) (GPUI + DirectComposition).
> This directory is archived for historical visual/interaction reference and because a subset of
> pure C++ policy headers (`presentation_policy.h`, `reference_transport_values.h`,
> `transport_visibility.h`, and compile-check fixtures) are still referenced by legacy native
> verification suites (`Test-NativeSources.ps1` / `reference-ui` in `Test-Suites.json`).
>
> Do **not** add new product features to `native/ui_winui/`. Shared headers are being migrated
> cleanly into `native/src/` with compatibility shims where required until `reference-ui` tests
> are retired.
