# Generating a printable design

The assistant can create and edit OpenSCAD designs inside the slicer. A successful build puts the chosen mesh on the plate and shows a **Discard** button. Rejected drafts remain outside the project. Changing the code of a part rebuilds the other parts that share its program. The session keeps the selected source, dimensions and assumptions for later edits. Exporting an STL does not preserve this editing history.

## Give the assistant the dimensions that matter

For example, ask it to make a wall hook for two M4 screws, with 4.5 mm through openings 43 mm apart. A later request to change the roof of each hole should preserve both the screw clearance and the spacing. The assistant receives the active material, nozzle, resolved line widths, layer heights, wall recommendation, support settings and plate context before choosing geometry. It can ask for a missing interface dimension or look up a setting if necessary.

The generated model card reports printed orientation dimensions. The tool result also records the original program dimensions and the diameter of a straight shaft that can pass through each specified opening. A round horizontal hole may carry a roof quality note even when the slicer needs no supports.

Enable **Send generated design views to this model** in the assistant settings to send a 768 × 768 sheet with front, right and isometric views. A fourth panel shows the top of a recognized creative design, or the central XZ section for other designs. The top view makes it easier to see flat silhouettes, open rims and repeated motifs. Visual observations are advisory. A visual follow-up can incur an additional provider charge. The setting is specific to the provider and model. Chat-completions routes, including DeepSeek, start with this option off. Anthropic retains its earlier image-enabled default. Check that the selected route accepts images. Turning views off removes the generated images from subsequent requests in the chat. It cannot retract images already sent.

## Creative requests

For toys, planters and decorative models, describe the view that matters, the features that need to stand out and where to leave space. The assistant gives the model short guidance on silhouette, proportion, transitions and decorative spacing. It keeps the configured reasoning behavior for creative designs even when a primitive such as a block appears in the description.

Distinguish the straight-sided body from the finished size. For example, a planter with a 64 mm square body and 2 mm raised tiles on each side is 68 mm across. If the planter must fit inside a 68 mm opening, state the finished envelope and any required clearance separately.

## Which checks block an import

For a new design, an unsupported probe can produce a **review warning**. A suggested gap station, cylinder section or open passage that the worker could not measure is not proof of a dimensional mismatch. The report retains the original failed checks, marks them for review and uses `needs_review`. The user should inspect those features before printing. Explicitly bound prompt measurements (including recognized gap and slot widths), shared pin checks, detected blocked holes, solid count, mesh validity, build volume and assembly checks remain mandatory. A swept cross section and a blank diameter before cutting can differ from the final axis-aligned dimensions. The worker checks for a matching diagonal or remaining rim in those cases. An existing model's stored checks remain strict.

For a new single program with an invalid measurement specification, the assistant can retain the original checked source and part names locally. It requests a corrected `design` through `repair_model` before the first render. This option is unavailable for editing an existing model, swapping programs or revising a measured failure. It uses the rejected-arguments budget. A correction can combine compatible duplicate dimensions where zero means unspecified. The worker preserves nonzero axes, previously valid hole and feature checks, solid count and tolerance limits. A valid correction is checked against the original request and runs through the normal build and geometry checks.

## Direct OpenSCAD creation with DeepSeek

The assistant recognizes more singular creation requests in Chinese, English, French and Spanish. It distinguishes an object count from details such as three holes in one part.

On a new, empty plate, an unambiguous first text request for a dimensioned part can go directly to DeepSeek. The first call includes the original request and brief source instructions. The slicer can add one compatible, locally defined component signature for a stand, clip, hook, shaft, linear ramp, slotted bar or bolt-circle flange. The tool catalog, setting values and project inventory stay out of this request. The model returns one OpenSCAD program. Users who request source text without adding a part, edits to existing objects, image inputs and mixed operations retain the conversational workflow. Two named parts can use an explicit selector. Ambiguous assemblies stay in the normal tool workflow.

Only a complete source response can start the local build. The application rejects file access, partial replies, extra code fences and unsolicited tool calls. The local adapter selects a new object, retains the source for edits and derives checks from the user request. It can recognize an explicit overall XYZ size, a continuous width/depth/height description, and the functional dimensions described below. Each declared part must form one solid. An empty plate is checked again before import. A printable mesh can still have wrong internal details. Review dimensions and fit before printing.

Compiler diagnostics or concrete pre-import geometry failures can trigger bounded repairs using the original code and targets. Timeouts and advisory print feedback alone do not request code changes. A successful build ends with the local result card, dimensions, print advice and Discard. If sending generated views is enabled, the assistant can still review the view. No additional generation is needed to paraphrase a successful local check.

### Local geometry checks

Routing distinguishes geometric descriptions such as “a horizontal slice” and “projects upward” from requests to slice, save or edit a project. A mixed request still uses the interactive tools. Ordinary Chinese creation phrases and polite prefixes are recognized. Routing is conservative and cannot infer every intent.

Before rendering a new program, a bounded check looks for open edges and inconsistent face order in small literal polyhedra. It also checks the direction of exterior support faces. This can prevent a Boolean operation from silently cutting the wrong shape. Computed point lists, uncertain branches and complex module calls pass through to OpenSCAD. The check never reverses faces automatically. Intentional inner cavities can have the opposite orientation from the outside wall.

A separate check reads the mesh in its original program coordinates. For explicit round through holes along X, Y or Z and vertical rectangular or obround through cuts, it compares the requested profile against the unobstructed projection through the whole part. It can check a minimum count and dimensions without an assumed center, including on a slope. A profile match alone does not establish placement or pitch. Ambiguous requests add no constraint. Very large or ambiguous projections request review.

For a named body and lid with an explicit gap per side but no assembly placements, the checker samples wall separation in a centered, aligned position with the lid seated on the rim. It samples 48 depths along the two central cross sections. The result card reports the smallest sampled gap or tells you if it could not be measured. A discrepancy in this assumed pose requests inspection without triggering automatic repair. Off-center tabs, flexibility, insertion and actual printed fit are outside the scope of these samples. Explicit assembly checks still use the declared poses and clearances.

## Tool contract

`generate_model` accepts a complete program, a name, an empty object ID for a new design, an optional list of named parts, and a `design` object. An example for one part follows.

```json
{
  "name": "Mounting bar",
  "object_id": "",
  "code": "difference(){cube([64,20,4]); for(x=[10,53]) translate([x,10,-1]) cylinder(d=4.5,h=6,$fn=64);}",
  "design": {
    "requirements": ["Two M4 through openings 43 mm apart"],
    "assumptions": ["4.5 mm clearance diameter"],
    "derived": ["Second opening at X = 53 mm"],
    "parts": [{
      "part": "",
      "size_mm": [64,20,4],
      "solids": 1,
      "holes": [
        {"axis":"z","center_mm":[10,10,2],"diameter_mm":4.5,"nominal_mm":4},
        {"axis":"z","center_mm":[53,10,2],"diameter_mm":4.5,"nominal_mm":4}
      ]
    }],
    "verify_slice": true
  }
}
```

- `size_mm` measures the complete envelope, including protrusions. `body_size_mm` measures the distance between dominant flat outer faces along each requested axis before applied relief. The two targets can coexist. Each uses XYZ order and zero skips an axis. The mesh report uses null for an unmeasured body axis. Use this check only when the main faces remain exposed. Curved, tapered or heavily covered surfaces may yield no reliable plane pair. A missing pair blocks a declared body check.
- Dimensions are in millimetres in the original program coordinate system. A zero extent leaves that axis unconstrained. The default dimensional tolerance is 0.2 mm. Through openings use one principal axis and a point on the centerline. Nominal hardware size and modeled clearance stay separate. Only declared targets can be checked.
- The worker checks topology, solid count, envelopes, through passages, available build volume and print features. It uses the representative instance on the current plate for a retained scale or rotation. Set `support_free` only for an explicit support constraint. On a new text request the assistant treats a model-suggested support constraint as advisory when it detects no mention of supports. Support advice also influences ranking. `verify_slice` requests an actual plate slice after import. A failed or unavailable slice remains a separate result and the imported model can be discarded.
- A failed draft returns the measured issues and a repair budget. Use `repair_model` with exact old/new text pairs for a code error. If a probe could not be measured, the worker may offer a measurement-only repair as described below. Two repairs are allowed in total. A repeated failure ends the loop early. `get_model_source` returns the accepted code and its targets. `edit_model_code` retains those targets unless supplied with a replacement specification for a changed request.
- For a difficult new design, `alternative_code` can offer a second solution under identical targets. Both are built privately. Passing designs outrank failed ones. The worker ranks passing designs by print risks and favors the primary on a tie. If both fail, repair the primary. The score is a heuristic.
- `list_design_components` looks up 16 local modules, including rounded and snap boxes, clips, stepped profiles, cutters and stands. Trusted definitions are added locally after code validation. Free-form programs still work. `search_design_references` retrieves tested examples for a wall hook, snap enclosure and phone stand.
- For mating parts add `design.assembly.placements` with one rotation and translation per part in assembled coordinates. Declare `pairs` for clearances and straight-line insertion. The checker tests all seated pairs and the sampled motion against other parts. An explicit `allow_engagement` applies only to the named pair during insertion. Contact can be intentional. Excessive complexity produces an inconclusive result. Sampled positions cannot establish continuous motion, snap stiffness, strength or physical fit.

## Checking functional dimensions

Each part can declare up to eight `features` in the program's coordinate system. The worker checks these on the built mesh before importing it. Feature tolerance defaults to the smaller of 0.1 mm and the part tolerance. Each result includes its target, measurement and status. An unmeasurable required feature blocks import and returns a repair suggestion.

| Feature | Example | Measurement |
|---|---|---|
| Outside cylinder | `{"kind":"cylinder","axis":"z","diameter_mm":10}` | Minimum and maximum diameters at five interior sections. Add `center_mm` and `length_mm` for one straight section of a shaft. |
| Through bore | `{"kind":"bore","axis":"z","diameter_mm":3.4}` | Clear diameter through the complete part. Defaults to the center of the bounding box. Use an entry in `holes` with a center and nominal diameter for a screw. |
| Round blind pocket | `{"kind":"pocket","axis":"z","side":"max","diameter_mm":4.6,"depth_mm":7}` | Entry, floor depth, clear diameter including facets, and wall sections. The mouth must lie on the selected outer face. Use `side:"min"` for the other end. |
| Gap | `{"kind":"gap","axis":"y","width_mm":13,"center_mm":[12,10,7.01]}` | Distance between the two facing walls through a point inside the gap. Without a point the worker looks for a raised seat along `up` (default Z). Ambiguous seats require an explicit point. |
| Stair block | `{"kind":"steps","axis":"x","up":"z","lengths_mm":[14,8,18],"heights_mm":[4,9,13]}` | Each full-width tread, its position and its absolute height above the base. This check is for straight rectangular steps without extra cutouts. |
| Stepped shaft | `{"kind":"shaft","axis":"z","lengths_mm":[4,12,6],"diameters_mm":[18,12,16]}` | The outside diameters, lengths and transitions of coaxial cylindrical sections. A central through bore can be checked separately in `holes`. |
| Rectangular opening | `{"kind":"window","axis":"z","along":"x","length_mm":24,"width_mm":7,"depth_mm":3}` | Shape, clear dimensions, center and floor. Omit `depth_mm` and `side` for a through cut. |
| Rounded slot | `{"kind":"slot","axis":"z","along":"x","length_mm":24,"width_mm":7}` | Total length including the two semicircular caps, width and clearance. Length must exceed width. |
| Cable clip | `{"kind":"clip","axis":"z","along":"y","diameter_mm":9,"width_mm":3.5,"wall_mm":2}` | Cable seat and open jaw clearance along the length of the clip. `axis` follows the cable. The opening faces the positive `along` direction. Supply `center_mm` when the seat is off center. |

For stair blocks and shafts, supply 2–12 lengths and the same number of heights or diameters, ordered from the minimum coordinate on the chosen axis. Combine adjacent sections of equal size. The cut checks assume a flat entry on the selected outside face. They examine the opening contour at three sections and check minimum clearance through the cut. A localized widening between sections may go undetected.

The app can derive a profile from explicit lists of step heights and run lengths, shaft diameters and lengths, or labeled bushing and clip dimensions. A limited set of English and Chinese phrases is recognized. When available, `profile_target` is sent with the user turn and bound to the initial single-part request. Unrecognized or ambiguous requests rely on the model's declared measurements.

For new single parts the app also recognizes a limited set of explicit English dimensions in millimetres, including outside diameters, centered blind pockets from the top and cradle depths with front stops. Other cases rely on the supplied targets. A passing score covers only the measurements listed in the result. Sampled sections can miss defects elsewhere. For new programs that use circles or cylinders and omit facet settings, the app records finer OpenSCAD defaults in the source. Explicit facet counts remain effective.

## Correcting a measurement

The worker records dimensions bound from the request in `measurement_sources.from_prompt`. Other declarations originate with the model. The same targets apply to both candidates and remain fixed during code repairs. In a new single-part request, an explicit through bore in a simple cylindrical spacer can be checked separately from the outer diameter. If a full-span cylinder duplicates the same declared through hole, the worker applies the bore check with the original diameter. If a transverse gap points down a co-centered through window, a unique width or length match identifies the correct transverse axis. The result records these corrections and the original probes.

For two aligned ears around a clevis pin, the specified point may lie between the ears. The worker first checks clearance over the entire pin path. When it cannot find enclosing material at the requested station, it looks for separate walls on both sides and checks round sections at their interiors. Use `paired: true` on a hole or bore to require two walls even when the station lies inside one ear. For some unambiguous English requests for a common pin through both ears, the app binds this requirement automatically. The result lists both stations and their minimum and maximum diameters. A missing ear, a blocked axis, an open slot or a wrong diameter still fails the paired check.

Only a failed new design can return `probe_options`. The assistant can supply one of the listed indices and a point in program coordinates, for example `{"probe":{"part":"","hole":0,"center_mm":[4,8,15]}}`. For an X-axis through hole, only X may change. The Y and Z coordinates fix the centerline. A gap without a declared center can receive an interior point if automatic detection failed and there are no prompt-bound features. A measured dimensional mismatch requires an actual geometry correction. Probe repairs preserve source, dimensions, tolerances, assembly and print constraints. The worker runs all checks again. Only one probe correction is permitted within the two-repair budget.

For a T groove, measure the clear span across the walls at each level. For a flattened bore, central gap measurements cover the sampled spans only. They do not prove the entire profile. Use the finished extents for a snap lid or a notched blank.

## Reasoning limit

The configured OpenRouter DeepSeek Flash route shares its completion limit between reasoning, visible text and tool calls. The assistant checks the terminal stream status as well as token counts. A complete length stop with no usable output and the entire configured 16,384 or 32,768 token allowance spent on reasoning can trigger one additional request. The retry preserves the selected reasoning effort. It allows up to 32,768 tokens for a low-effort request or 64,000 for a high-effort request. This is a fresh generation and can incur additional usage. Later requests resume the normal limit.

The retry preserves completed lookups. A single rejected new draft can also remain in history if the application confirms that nothing was imported. Only the next empty response is retried. A previous project action or mixed batch still prevents recovery. It cannot replay a project action, a partial tool call or a displayed answer. It shares a single recovery allowance per user turn with the malformed-tool correction. Missing usage data, unsupported routes and interrupted connections do not qualify. If the replacement fails, the assistant stops instead of retrying it again.

## Reusable components

The assistant can receive up to two matching component records with the current request. `list_design_components` without a query returns a compact signature index. Querying a name or keyword gives the full description and example. Programs can call the modules directly without loading a file.

| OpenSCAD call | Meaning |
|---|---|
| `orca_linear_ramp(70,24,3,18,6);` | A 70 × 24 mm base. Thickness rises along X from 3 to 18 mm with a final 6 mm plateau. |
| `orca_bolt_flange(56,6,20,40,4,4.5,45);` | A 56 mm flange with a 20 mm bore. Four 4.5 mm holes on a 40 mm bolt circle start 45° from +X. |
| `orca_slotted_bar([80,20,5],46,20,6);` | Two 20 × 6 mm obround through slots with 46 mm center spacing. Use zero pitch for a single slot. |
| `orca_step_block([[14,4],[8,9],[18,13]],16);` | Each pair is an X run and absolute Z height. The last argument gives the width in Y. |
| `orca_stepped_shaft([[18,4],[12,12],[16,6]],7);` | Each pair is an outside diameter and length in Z. The last argument gives the bore diameter. Use zero for a solid. |
| `orca_obround_slot(24,7,9);` | Subtract this centered cutter for a 24 × 7 mm slot spanning 9 mm in Z. |
| `orca_counterbore(4.5,5,8,2);` | Subtract at the top face of 5 mm stock. The through opening is 4.5 mm and the 8 mm head recess is 2 mm deep. Check the head seat separately from the through opening. |
| `orca_wall_hook([68,36,14],6,7,4.5,48);` | Side-printed hook with a 6 mm back, 7 mm arm and two 4.5 mm roofed holes at 48 mm pitch. |
| `orca_phone_stand(72,62,82,18,15,5,8);` | Width, depth, height, cable opening, cradle depth, wall and stop height, all in mm. |

The [parametric replay](../scripts/ai_assistant/replays/parametric_profiles.json) exercises the six original components in this table. It accepts eight valid designs and rejects the five named negative controls. Each accepted part is discarded to leave the test plate empty.

## Cost and verification

Recognized DeepSeek design requests use lower effort for routine shapes and follow-up answers, and higher effort for complex interfaces and repairs. The per-response limits are 16,384 and 32,768 tokens respectively, including reasoning. Unrecognized tasks retain the provider default. A route that rejects optional settings can retry without them.

The app discards leaked DSML tool instructions and can request one fresh native response. When a reasoning-only cutoff is ineligible for the single recovery described above or the recovery also fails, the assistant stops and reports the cutoff. Partial calls never run. While a draft is pending, the assistant can repair it or ask for clarification. Two rejected argument submissions can end the draft even before the geometry repair limit. Once the draft reaches its limit, the assistant can only explain the outcome for the remainder of that turn. Script records include available usage and recovery events.

The `design_repair_bounds.json` replay verifies that calls queued before a draft failure do not consume its repair allowance, attempts to bypass a rejection with a primitive are blocked and a subsequent turn can create a fresh design.

See the [benchmark instructions](../scripts/ai_assistant/design_benchmark.md). The separate replay files in `scripts/ai_assistant/replays` exercise a failed creation and edit followed by repair (`design_repairs.json`), a better alternative (`design_compare.json`), and rejection of a repeated failure (`design_repeat_stop.json`). Those replays deliberately contain failed calls. In the first two, the accepted width is 20 mm. In the last, the plate stays empty.
