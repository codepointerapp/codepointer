# ui.doc

Pure, zero-FFI committed UTF-8 document shared by independent editor sessions (`namespace ui.doc`; `caps: []`). Marked text, fonts, hit testing, and OS editing policies live outside this package.

## Key files

- `package.blood` — package manifest
- `contract.blood` — public `Document`, `EditorSession`, `Selection`, `ByteSpan`, `Edge`, `Edit`, `EditDelta`, `HistoryLimit`, and `remap_span` API
- `doc.blood` — committed splice storage and undo/redo replay internals
- `limit.blood` - grapheme-safe `LengthLimit` and `LengthLimit.Unit` helpers
- `doc_tests.blood`, `limit_tests.blood` - unit and property tests

## Check & test

```sh
blood check pkg/ui/doc/
blood test pkg/ui/doc/
```
