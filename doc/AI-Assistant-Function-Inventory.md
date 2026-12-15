# AI assistant function inventory

Draft for product review and process-test planning. The provider and MCP entries have been updated since the October 2026 baseline. End-to-end and physical-printer validation vary by function.

Companion document: [Proposed process-test scope: effectiveness of print recommendations](AI-Assistant-Test-Scope.md).

## 1. Project Introduction

The assistant is a conversational interface inside Snorca/Snapmaker Orca for understanding an FFF printing project, editing supported models and settings, and explaining an existing slice. It connects to a hosted or local AI service. The model requests actions through a fixed tool interface; local application code checks targets, types, ranges and project freshness before changing anything.

“Project Introduction” here covers the product overview and project entry/context. Opening, importing, saving and exporting ordinary projects remain native slicer workflows; they are not assistant file-management tools.

### Project and assistant functions

| ID | Offered function | Capability boundary |
| --- | --- | --- |
| P01 | Open the assistant sidebar from the sparkle tab on the right edge of the 3D view (Prepare and Preview); hide it with its close button and resize it by its left edge. | Hiding cancels an active request and retains the conversation in memory. |
| P02 | Natural-language requests, follow-up questions, streamed answers and a new conversation. | Chat text is saved locally and can be reopened after a restart. Attachments and prior approvals are excluded from history. Saving a different model, endpoint or provider starts a new chat, even if the new provider uses the same model ID. |
| P03 | Attach, preview and remove PNG/JPEG images; retain sent images in conversation context. | Up to four attachments per message. No automatic viewport capture, camera access or video analysis. The selected model must support images. |
| P04 | Choose a saved custom provider or one of eight built-ins (Snapmaker AI Gateway, OpenRouter, Anthropic, DeepSeek, BigModel, BigModel Coding Plan, Qwen and Kimi). | Built-in endpoints are fixed. Each provider has an editable model ID. |
| P05 | Save the provider and model, replace a key or clear it and choose **Save**. | The OS credential store separates keys by data directory and provider. Custom keys also depend on the normalized endpoint. Editing that endpoint clears the loaded key and disables generated design views. |
| P06 | Inspect model/object/part/instance IDs, names, dimensions, transforms, plate membership, active-plate bounds, text and available physical/mixed filaments. | Context is structured data, not a transmitted mesh or rendered image. Settings tools target active-plate objects. Ambiguous intent still needs clarification. |
| P07 | Show tool activity and edit summaries; stop a request; review a cumulative preview using Apply changes, Dismiss and Revert changes. | Automatic edits are already visible in the project before Apply. Apply accepts them; it does not execute them again. Later manual edits end the preview, keep both sets of changes and show "Changed manually"; the chat continues from the current project. |
| P08 | Export public assistant context and schemas, and import an offline proposal through Settings > Developer tools. | Intended for diagnostics and repeatable tests. Proposal import uses the same local validation and preview path; this is not ordinary project import/export. |
| P09 | Use [Assistant > Settings > Add provider](AI-Print-Assistant.md#add-a-custom-provider) to configure an OpenAI-compatible Chat Completions profile. Both additions and removals require **Save**. | Requires streaming and tool calls. Custom requests omit provider-specific options. HTTPS and a Bearer key are required except on loopback (`localhost`, `127.0.0.1`, `[::1]`). |
| P09a | Use 101 commands shared by built-in chat and MCP. MCP also offers `preview_resolve`. | Normal chat exposes 20 core tools, three discovery tools and up to eight relevant commands. Specialized design steps retain their smaller tool sets. See [tool risks and approvals](AI-Assistant-Tool-Risks.md). |
| P10 | On Windows, use **Assistant settings → Set up MCP** to register a [local agent](AI-Assistant-MCP.md). Grant access with **Enable MCP**. | Native stdio and optional authenticated loopback HTTP. No slicer API key required. Enabling MCP discards unsaved provider edits. Disabling ends access and keeps completed changes. |
| P10a | For Codex or Claude Code, use **Show recommended permissions** and **Copy permissions** to [merge client rules](AI-Assistant-MCP.md#recommended-client-permissions). | Setup displays suggestions after registration. Users merge the rules themselves. Client policy and automatic review affect whether a prompt appears. |
| P10b | Inspect the [MCP risk level](AI-Assistant-Tool-Risks.md#mcp-risk-levels) and effect in `tool_list` or `tool_describe`. | The 102 commands include 36 high and 15 critical tools marked sensitive. For ambiguous destructive requests, the instructions tell the agent to ask in its own chat and wait, even in auto mode. |
| P11 | Select Read-only, Ask first, Approve for me or Full access from the composer. | [Advanced tool permissions](AI-Assistant-MCP.md#tool-permissions) offers separate chat and MCP modes and shared blocks. Fresh chat defaults to Approve for me. MCP delegates approvals to its client unless Read-only is selected. Chat Full access lasts one session. |

The default provider is the Snapmaker AI Gateway, the company's internal gateway, with `deepseek-flash`; it is reachable only on the company network. The direct DeepSeek connection also defaults to `deepseek-flash`; model defaults are configurable and may change with provider availability.

A typical workflow is: open a project in the slicer, choose the assistant's edit scope, describe the task, inspect the cumulative live preview, keep or dismiss it, and use the native slicing workflow to evaluate the result.

Saving or exporting a project while a live preview is pending can include those visible edits. Dismiss the preview first if the edits should not be saved. Starting a new chat dismisses a pending preview; accepted changes remain.

## 2. Model Editing

### Automatic model operations

The following 20 operations are exposed through `propose_model_operation` and can update the cumulative preview after validation. Work occurs on the current project, using stable IDs and a model context that nobody but the assistant has changed since it was read.

| ID | Operation | Offered behavior and boundary |
| --- | --- | --- |
| M01 | `transform` | Move, rotate, scale, resize to XYZ dimensions or mirror an object instance or part. Uses mm/degrees and the target centre; an explicit instance can be targeted. |
| M02 | `drop_to_bed` | Place the object's instances on the build surface. |
| M02a | `reset_layer_heights` | Remove the object's variable layer height profile, inside the preview. Refused when the object has none. |
| M03 | `add_primitive` | Create cube, cylinder, sphere, cone, torus or wedge geometry. Create a standalone solid object or add a solid, negative, modifier, support blocker or support enforcer to an existing object. New standalone shapes default to the active plate centre with their bottom on the bed; an explicit position denotes the world-space centre. |
| M04 | `add_text` | Add editable native raised or engraved text to a flat axis-facing surface. Supports face, size, depth, bold style, offset and rotation. Curved placement requires the native editor. |
| M05 | `edit_text` | Replace an existing native text part and place it on the specified face. It is not a general converter for arbitrary imported lettering meshes. |
| M06 | `duplicate` | Duplicate an object with new IDs and a world-space offset for each copy; 1–20 copies per operation. |
| M07 | `delete` | Remove an object or specified part through the preview workflow. Removing the last solid part requires deleting the whole object. |
| M08 | `rename` | Change an object or part name. |
| M09 | `set_part_type` | Convert a part to solid, negative, modifier, support blocker or support enforcer. At least one solid part must remain. |
| M10 | `assign_filament` | Assign an available physical or mixed filament to an object or part. Does not load an arbitrary filament profile or change the physical printer. |
| M11 | `paint_surface` | Paint color, support, seam or fuzzy-skin channels on whole mesh facets selected by face direction and/or a world-space box. Supports channel-appropriate painting, enforcement, blocking and erasing. Other facets retain their painting. Precise brush strokes require the native editor. |
| M12 | `split_parts` | Split a disconnected volume into parts while preserving its transform. |
| M13 | `boolean` | Union, subtract or intersect two parts of the same object. Consumes the second part and replaces result geometry; painting/text metadata on the result is cleared. |
| M14 | `simplify` | Reduce a part's triangle count with the native algorithm, using a 1–95% requested reduction. Clears painting/text metadata on that part. |
| M15 | `cut` | Cut an object with a world-space plane and retain the upper side, lower side or both. Connectors and dovetails require the native cut editor. |
| M16 | `create_mix` | Create a native recipe from loaded, compatible physical filaments and optionally assign it. Supports component percentages, simple/layer-cycle distribution, manual patterns and gradients. Components must be distinct and percentages total 100; three or more components require layer-cycle distribution. |
| M17 | `match_color` | Use the native color solver to choose a recipe for a target RGB color, then create/optionally assign it. Preview color is approximate; physical color accuracy is not guaranteed. |
| M20 | `add_feature_modifier` | Add a modifier volume around one feature, several, or every feature of one or more kinds from `get_model_features`, grown by a margin: a stack of prisms fitted to the solid it holds (`mesh`), or the bounding box (`box`). Its settings apply only inside it; the result gives the length of its cut through solid material and names the wall settings that cut would split. Wall settings the slicer reads once per layer are refused. Requires a current feature report for the object. With `type` `support_blocker` it places a support blocker instead, which takes no settings: on an overhang the `mesh` shape covers the whole underside the supports would hold up there, and the result gives that area. |
| M21 | `set_modifier_settings` | Change or remove settings of an existing modifier volume, under the same rules for wall settings. |

Simplify, Boolean, Cut and text accept up to 5,000,000 triangles. Simplify counts the chosen part, Boolean counts both inputs together, and Cut and text count the object's solid parts and negative volumes. Simplify, Boolean and Cut run mesh calculations in the background. The panel shows elapsed time and Stop discards the result. Text and final object creation stay on the UI thread. The refusal names the limit and says where the slicer's own tool is. Other limits and parameter types come from the operation schema. Modifier settings accept per-region keys only (walls, infill, speeds and similar), validated over the object's settings; a single value fills a per-extruder setting. Layer height and other object-wide settings cannot vary inside a modifier.

### Feature detection

`get_model_features` reports an active-plate object's printing features before slicing, with fixed-rule advice on whether it needs supports, which cavities to keep them out of and whether a brim fits, using the object's effective settings: overhangs graded like the slicer's overhang speed bands, bridges (Orca's bridge detector, anchored at both ends), floating areas, thin walls, details finer than a line, small sections, thin plates, vertical and horizontal holes, cavities, narrow gaps, flat tops, shallow slopes, curved surfaces, sharp edges, bed contact, material boundaries, painted regions and text. Each feature has an ID, a world bounding box and measurements; the report defines every kind it returns and is capped per kind. Detection runs in the background on a copy of the model and stops when the user presses Stop. Model parts are united and negative volumes subtracted as the slicer does. Overlapping parts are resolved to about two line widths. Thread detection and recognising lettering in imported meshes are not implemented.

An object's features are read up to 5,000,000 triangles in its solid parts and negative volumes; measured at 0.2 mm layers, half a million take under 1 s and five million about 7 s in the background. `propose_settings` refuses to turn supports on for an object whose features have not been read, and when supports are turned on the application adds the support blockers for closed cavities itself, in the same preview.

### Warnings before printing

Without a model and whether or not the panel is open, the application checks the active plate's objects by fixed rules and shows a warning in the 3D view: an object at 80 % or more of the printer's height; supports off where areas start in mid-air, overhangs pass the profile's support angle or bridges are longer than 10 mm; supports on where they would grow inside a closed cavity. The warning's link opens a card in the panel with a tick box per fix. Confirm runs the fix as an ordinary preview (supports on for the object, blockers in its cavities), which Apply changes keeps and Dismiss removes; Not now is remembered while the object stays as it is. Height has no automatic fix.

### Generated designs

`generate_model` builds OpenSCAD code written for printing: the prompt carries the rules (largest flat face on the plate, no surface past the support angle, bridges of at most 10 mm, wall and clearance sizes from the project's line width). A design is one solid or up to eight named parts of one program; each part is built on its own and becomes an object at a free place on the plate. The application puts every part's lowest face on the plate and lays it another way up when the way it was drawn has nothing flat on the plate, needs supports where another way up needs none, or stands tall on a narrow face. Each object is then read by the rules of `get_model_features`, and the result says whether it needs supports and why. A change rebuilds every part from the one program and leaves a part alone whose solid is the same. One card per design has Discard, which removes a new design or brings back the version before a change.

### Native editor and action handoffs

These are two additional operation types. The assistant dispatches workspace actions after the applicable mode and tool checks. Native editors can still require user input. Availability depends on selection, printer technology, platform features and whether another editor/job is active. Opening or dispatching a tool is not proof that its work completed.

| ID | Operation | Complete offered choices |
| --- | --- | --- |
| M18 | `open_editor` | Move, rotate, scale, lay flat, cut, boolean, supports, seam, fuzzy skin, color painting, text, SVG, measure, assembly, simplify, brim ears, variable layer heights, color mixing and repair. |
| M19 | `native_action` | Arrange, orient, split into objects, merge objects, separate instances, fill the bed with instances and fit to the print volume. |

An outstanding automatic preview must be accepted or dismissed before a native handoff. Arrange/orient may continue as background jobs; other actions may open native dialogs. Repair is subject to the native build/platform's availability. Native actions are not included in the assistant's cumulative automatic-preview transaction.

## 3. Configuration Modification

### Writable scopes

| ID | Scope | Target and boundary |
| --- | --- | --- |
| C01 | Object | Sparse settings overrides on a supported object on the active plate. A sole object can be inferred; multiple objects require explicit IDs. |
| C02 | Global process | The currently edited shared print/process preset. Works without an object, including on an empty plate or with complex objects. |
| C03 | Global filament | The currently edited filament preset. Does not select an arbitrary filament slot automatically. Works without an object. |
| C04 | Printer (not writable) | Printer settings are read-only for the assistant in every scope and have no entry in the dropdown. The assistant names the setting and value for the user to change in the printer preset. |

The user selects the writable scope in the assistant dropdown. The assistant can inspect public values from other scopes, but cannot switch the dropdown itself. Global preset edits do not remove plate, object or part overrides; those overrides may mask the resulting effect. Presets are not automatically saved as permanent user profiles.

### Configuration functions

| ID | Offered function | Capability boundary |
| --- | --- | --- |
| C05 | Read current settings and search the catalog by key, label, category or description. | Empty search lists the current catalog. Values must be interpreted according to scope and override source. |
| C06 | Propose typed settings changes with explanations and dependencies. | Only keys exposed in the current catalog are editable. Types, ranges, enum choices, array lengths and native configuration dependencies are validated locally. |
| C07 | Apply validated settings to the cumulative preview; refresh native controls and slice validity. | A failed operation must not leave a partial settings patch. Earlier successful steps in the same preview may remain available. |
| C08 | Keep, dismiss or revert the settings preview. | Revert must not overwrite later conflicting manual edits. Native preset normalization that changes additional unproposed values causes rollback. |
| C09 | Ask the user before changing a keep-default setting. | Nineteen process settings whose defaults already print well (eighteen from Snapmaker's print experts and the wall order from their v0.7 review) are marked `keep_default` in the catalog. A proposal that changes one pauses on a confirmation card showing the current and proposed value. Allow applies the whole proposal; Keep the defaults applies none of it. Modifiers and proposals loaded from a file cannot change these settings. |

The catalog covers the native editable FFF settings that pass the assistant's scope and visibility filters: layer height and line width; walls and wall generation; infill and solid surfaces; seams and surface effects; supports, rafts, brims and adhesion; bridging and overhang behavior; speeds, acceleration and jerk; temperature, cooling, flow and retraction; multimaterial behavior; and the custom G-code fields of process and filament presets. Printer settings, including machine geometry and limits, are listed as read-only values.

This inventory is complete at the function/operation level. Individual parameter keys are generated from native configuration definitions and the selected presets. The only fixed lists are the printer settings, which are never editable, and the nineteen keep-default settings of C09 (`keep_default_settings()` in `src/libslic3r/AIPrintAssistantCatalog.cpp`). For a release's exact parameter inventory, export the context for every scope and representative printer/filament profile, or collect `search_settings` with an empty query. Keep key, type, unit, range, enum values, vector length and value source with the test baseline.

Object-scope mutation currently requires solid geometry and one instance. Solid multipart objects and negative volumes are supported, including supported native lettering. Variable layer height, height-range overrides, settings/support modifiers, material-specific overrides and part-level settings other than extruder assignment block automatic object-settings edits. Inspection remains available. These restrictions do not block global preset edits and do not define the eligibility of independent model tools.

Excluded configuration includes SLA settings, read-only/internal fields, preset inheritance/bookkeeping and printer connection credentials. Editing a custom G-code setting changes configuration text; it does not execute the commands or edit an already generated G-code file.

## 4. Slicing Process Control

The current implementation offers native pre-slice checks, slicing the active plate, and slice inspection. It does not cancel, pause or compare slicing jobs.

| ID | Offered function | Capability boundary |
| --- | --- | --- |
| S01 | Report active-plate slice availability. | Distinguishes available, unavailable, processing, stale, needs-slice and saved-but-not-loaded states. Refuses to read results while jobs or configuration updates make them unsafe/stale. |
| S02 | Summarize an existing completed slice. | Reports estimated duration, time by extrusion role, filament volume/length/mass where available, native warnings and available conflict/out-of-bed/bed-mismatch information. Estimates are not physical measurements. |
| S03 | Inspect a band around a specified Z height. | Reports move counts, extrusion roles, speed, fan, temperature, line width, layer height and volumetric-rate ranges; bounded move samples and relevant G-code lines. The band covers the whole active plate, including repeated heights in sequential printing. It does not isolate an object's complete path. |
| S04 | Read a numbered excerpt from the application's current slice G-code. | Requires a fresh slice ID. At most 200 lines/64 KiB per call; individual long lines are truncated. Does not accept arbitrary file paths, write files or execute G-code. |
| S05 | Explain likely causes and next steps using slice evidence, settings and attached images. | Must distinguish observations from hypotheses, explain unavailable/stale evidence and ask for relevant missing information. Cannot verify physical print success. |
| S06 | Report native pre-slice checks on every turn. | Per-object mesh repair and placement issues, the last validation verdict and the slice blockers of the active plate. A pending background update marks the verdict as pending. |
| S07 | Slice the active plate and return the outcome. | Uses the native Slice plate action and its confirmations; reuses an up-to-date slice; reports native print warnings, G-code checks or the slicing error. After an earlier slice of the plate in the conversation it compares the two: time, filament, layer count and printed height, with a note when the top of the print was lost. Does not export, send or print. |

No assistant tool currently cancels or pauses a slicing job; runs automated comparison slices; exports a G-code file; submits/starts/stops a print; monitors a camera; or closes a calibration loop. The native slicer still owns those workflows. Applying edits notifies the native background-processing system and invalidates previous results; this does not constitute an exposed assistant slicing-control API.

## Tool interface and evidence

The complete top-level tool interface is:

| Tool | Function IDs covered |
| --- | --- |
| `get_model_context` | P06 |
| `list_model_tools` | M01–M21 discovery and availability |
| `propose_model_operation` | M01–M21 |
| `get_model_features` | Feature detection before slicing; feature IDs for M20 |
| `generate_model` | Build a design for printing from OpenSCAD code, as one solid or as named parts that each become an object; rebuild a generated one. The result has `print_check` per object |
| `edit_model_code` | Change a generated design by replacing named pieces of its OpenSCAD code; every part is rebuilt in place |
| `get_model_source` | Read a generated design's OpenSCAD code, its parts and their objects |
| `request_edit_scope` | Switch the settings edit scope under the active permission mode. Shared preset access is tied to the selected preset |
| `show_in_app` | Point at settings, 3D-view tools, views and sidebar places step by step, as a card of Show buttons; changes nothing |
| `ask_user` | Put one decision to the user as options with gains and costs; an option's `feature_ids` are marked on the model in its colour |
| `get_print_context` | C01–C05 |
| `search_settings` | C05 |
| `propose_settings` | C06–C08 through the preview workflow |
| `get_slice_context` | S01–S03 |
| `read_gcode` | S04 |
| `slice_plate` | S06–S07 |
| `search_knowledge` | Knowledge lookup: machine specs, error codes, maintenance, calibration, materials and print-failure guidance |

S05 and conversational behavior are model behavior guided by the returned evidence, not separate tools. Provider setup, image selection and preview controls are application UI functions.

Sources of truth: [tool contracts](../src/slic3r/Utils/AIPrintAssistantChat.cpp), [model-operation catalog](../src/libslic3r/AIModelTools.cpp), [native adapters and slice availability](../src/slic3r/GUI/AIModelTools.cpp), [feature detection and modifier meshes](../src/libslic3r/AIModelFeatures.cpp), [settings validation](../src/libslic3r/AIPrintAssistant.cpp), [settings catalog filters](../src/libslic3r/AIPrintAssistantCatalog.cpp), [slice inspection](../src/libslic3r/AISliceTools.cpp), [sidebar and preview controls](../src/slic3r/GUI/AIPrintAssistantDialog.cpp), and [credential storage](../src/slic3r/Utils/AIPrintAssistantCredentials.cpp).
