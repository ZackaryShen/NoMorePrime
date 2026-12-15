# Design benchmark

`design_benchmark.json` contains 20 prompts, baseline OpenSCAD, expected physical dimensions in millimetres, and a manual review point for each design. Use Node.js 18 or newer. The helper has no external dependencies and never launches the slicer or calls a provider.

## Reading the totals

The summary groups the runs by provider and model, with offline fixtures grouped separately. The first-pass measure uses the first generation result and the final measure includes any repairs. Timing runs from the first recorded turn event to the final successful generation tool result. It excludes process startup and the final prose response. Run each prompt more than once with a fixed route, printer profile and model before comparing versions.

The cache count uses reported hit tokens. Cost per passing design includes all priced requests, including those from failed designs. Missing prices, incomplete requests, an unfinished record or no passing designs result in an unknown cost. Keep prompt sets and account pricing comparable. Read the replies for unsupported claims and record physical fit separately.

## Repeatable geometry checks

Run these commands from the repository root in PowerShell. Use a fresh output directory and an empty disposable slicer profile with OpenSCAD available. The included slicer launcher normally uses the Windows user's profile. Use your isolated launcher instead if the profile is selected outside the application.

```powershell
node scripts/ai_assistant/design_benchmark.cjs prepare build/design-inputs
$records = @()
foreach ($number in '01','02','03','04') {
    $name = "design-offline-$number"
    $turns = (Resolve-Path "build/design-inputs/offline-$number.json").Path
    & ./scripts/ai_assistant/run_script.ps1 -Name $name -TurnsFile $turns -NoSave
    $records += "build/ai_runs/$name/record.json"
}
node scripts/ai_assistant/design_benchmark.cjs summary @records
```

Each file is an array of five deterministic tool-call turns. Each turn generates one design and presses Discard. If generation fails before a card exists, later turns may be incomplete. Rerun a subset in a separate directory with `prepare build/design-retry washer pin_socket`. The output is again numbered from `offline-01.json`. A custom launcher must put the array under `turns` and supply its own absolute `record` path.

The summary prints the case ID, design_check status and score, measured XYZ extents, solid count (`s`), passing bore count (`h`), support advice, and any discrepancies. A nonzero exit indicates an incomplete record or a check needing review. A measured pass requires valid meshes, the expected part and solid counts, dimensions and through openings within 0.2 mm in program coordinates, and clearance above any nominal screw diameter. Each required opening must match a different reported bore on the specified axis and transverse center. The pin and socket also require an assembly check. Offline cases verify their declared reference and component lookups and expect the plate to be empty after Discard.

The `review` field identifies details that still need inspection. The score is diagnostic. A geometry pass does not establish print success, strength, physical fit, or the quality of an assistant's response.

## Optional provider evaluation

`node scripts/ai_assistant/design_benchmark.cjs prompts build/design-prompts` writes one separate prompt file per case. Add case IDs to select a subset. Running those files through the slicer sends the prompt and context to the configured provider and can incur charges. Keep them separate from offline inputs. Use a new empty session for each prompt.

The same summary accepts those records. It compares the final design attempt to the fixture, independent of the model's declared dimensions. A different coordinate origin, named part layout or design without measured hole checks can require manual review. Read the answer and inspect the resulting geometry against the original prompt and the case's review point. The offline baseline measures the implementation of the design tools. Only prompt runs exercise model choices.
