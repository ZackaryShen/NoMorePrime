# AI assistant release notes

Release history for the portable Windows builds of Snapmaker Orca with the AI assistant. Newest first.

For how to use the assistant, see the [product guide](AI-Assistant-Product-Guide.md) and the [sidebar reference](AI-Print-Assistant.md).

## v0.10 — 15 December 2026

Windows portable build `Snapmaker_Orca_Windows_v0.10_portable.zip` from `feature/ai-print-assistant-v3`.

Download the [English and Simplified Chinese changelog](AI-Assistant-v0.10.html) and open it in a browser to switch languages and save the Markdown notes, command catalog and file inventory. The inventory records the v2 working tree when the changelog was prepared.

This release adds local chat history, message editing and resending, Qwen and Kimi, custom providers, tool permissions, background print checks, parametric components and geometry validation. Chat and MCP share 101 commands. MCP also provides `preview_resolve`, for 102 commands in total.

<details>
<summary>Earlier development notes. The tool counts and testing limits below describe that snapshot.</summary>

### Keeping changes and warnings in sync

- **Discard** restores the parts, painting, settings and instances of objects replaced or removed by a rebuild. If later edits would be lost, the card directs you to Undo. Placement of new parts uses the updated sizes of the other parts.
- With manual supports and no enforcers, **Before you print** offers to switch that object to automatic supports. It keeps the tree or normal style. Choose **Not now** to keep manual mode and paint the areas yourself.
- **New chat** clears old fix cards. A card cannot dismiss a different warning. A shared preset change while a question is open requires fresh confirmation.
- The assistant keeps the chat if saving a provider or model fails. Apply or dismiss any pending preview before switching. Reverting the latest preview leaves earlier applied changes marked as applied in the export.
- Follow-up reads detect changes beyond the displayed portion of long settings. Image-only requests use the interface language.

### Text that fits the panel

- Chinese text is no longer cut off at the panel's edge. The chat broke lines only at spaces, so a Chinese sentence was one word that could not be broken; it now breaks between characters. Long setting keys, paths and links break as well.
- Card titles, reasons, effects, outcome lines and the status line wrap instead of running out of the panel. Setting rows choose their one-line or two-line layout by the panel's narrowest width, and the tiles of a cost card wrap.
- The panel's left edge is easier to take hold of, the panel cannot be made narrower than 340 pixels (at 100 % scaling), and its width is remembered between sessions.

### The same support decision on every run

- Before the assistant enables supports, it checks for a current feature report on each affected object on the active plate. This now includes shared preset changes on plates with four or more objects. An object with its own support setting keeps that override.
- A file name such as **overhang_test.stl** no longer hides a warning about an island that starts in mid-air. Ordinary calibration overhangs and bridges still leave the support decision to you.
- The assistant now waits for validation and any required confirmation before adding cavity blockers. A rejected, outdated request leaves the model alone.
- When supports are turned on, the slicer adds the support blockers for closed cavities itself, in the same preview, and the card says **Supports kept out of cavities**. Before, the assistant had to remember to.
- Every turn the assistant is given each object's print risks, worked out by fixed rules, without asking for them.
- The support check now measures how far a long, narrow overhang extends past the material below. On the wall hook with 4.5 mm sideways holes, this removes two false warnings. The assistant still suggests a teardrop roof for new designs when the fit allows.
- A level ledge that rests on the layer below no longer counts as needing supports. The slicer supports only what reaches further beyond the layer below than its own margin (a third of a millimetre at 0.2 mm layers and a 30 degree threshold), and the advice now uses the same margin. A chamfer drawn as two steps of 0.2 mm had been reported as needing supports, and the slicer made none for it.
- Checked with two live runs of one request on the same model (**Optimise the print quality of this model.** on the lamp arm): the same six tool calls both times, supports turned on both times, and the same sliced result.
- The same two runs with the default model for OpenRouter, `deepseek/deepseek-v4.1-flash-1017`: both read the features first and asked before changing anything about supports. One card listed turning the arm onto its side first and the other listed supports first, so the choice put to the user was the same and its order was not. Where supports were chosen, the change was the same as the larger model's.

### Warnings before you print

- The slicer now checks the objects on the plate in the background, whether or not the assistant was ever opened. A warning appears in the 3D view when an object is taller than the printer can print or within a fifth of that height, when supports are off and it has areas that start in mid-air, overhangs steeper than the profile's support angle or bridges longer than 10 mm, and when supports are on and would grow inside a closed cavity.
- The warning's **Fix it** link opens the assistant on a **Before you print** card: one tick box per fix with the reason, **Show on the model** for the places it is about, **Confirm** and **Not now**.
- **Confirm** makes the fix as a preview, like any other change of the assistant: supports on for that object, blockers in its closed cavities. **Apply changes** keeps it and **Dismiss** removes it. **Not now** is remembered for the object as long as it stays as it is.
- The same card comes up at the end of a turn when an object whose features were read still needs supports and nothing was decided about them.
- From 80% of printable height up to the printer limit, the warning reminds you to check the space below the bed and first-layer adhesion. Above the limit it reports the excess height.
- For a part at least that tall and more than four times as high as its narrower horizontal dimension, the assistant declines to turn **Wipe on loops** on. This uses the same proportions as automatic orientation. Your existing settings stay as they are.
- When the slicer reports intersecting toolpaths, the assistant shows the two names and the height to check in Preview, even when it reads an existing slice. It leaves placement to you.
- The check runs in Prepare, for filament printers, never while the plate is being sliced. Setting `risk_check` to `0` in the `ai_print_assistant` section of the application's settings file turns it off.

### Larger models

- Features are read on objects of up to 5,000,000 triangles; the limit was 500,000. Only the object's solid parts and negative volumes count, no longer its modifiers and support blockers.
- Measured on a desktop of 2024, in the background, at 0.2 mm layers: 0.5 million triangles in under 1 s, 1 million in about 1.5 s, 2 million in about 3 s and 5 million in about 7 s, with the same advice as for the same shape at 22,000 triangles. A fine profile of 0.08 mm layers takes under 4 s at 2 million. **Stop** interrupts it within a layer.
- Fixed: round walls were reported as thin plates. A plain round column came back with dozens of thin plates that are not there, and at fine layer heights a large round piece took many times longer to read (88 s for two million triangles at 0.08 mm, under 4 s now). v0.9 has the defect. The support decision never read thin plates, so it did not change.
- The assistant now runs Simplify, Boolean and Cut in the background. All three accept up to 5,000,000 triangles, up from 500,000. The panel shows the seconds, and **Stop** ends the wait with nothing changed. A boolean cannot be interrupted, so one that was stopped finishes unseen and the next one waits for it. On a model of two million triangles a hole was drilled in 7 s and the result halved in 7 s; showing each new mesh then held the window for one to two seconds. At five million, simplifying to a quarter took 27 s.
- Cut calculates the two halves and their convex hulls in the background. On a sphere with 4.9 million triangles this took 18 seconds. **Stop** discards the result. A split or hull calculation already in progress finishes before the next mesh edit starts. Text still runs on the UI thread and takes about half a second at five million triangles.
- Each limit now counts what the operation works on (the part for simplify, the two parts for a boolean, the object's solid parts for cut and text), and the refusal says where the slicer's own tool is.
- Fixed: after a boolean, a simplify or an edit of lettering, the part kept the hull of its old mesh, which arranging and the plate's bounds go by. v0.9 has the defect.

### Generated models are designed for printing

- The assistant is told, without being asked, that every model it generates is printed on this printer: each part drawn lying as it prints with its largest flat face on the plate, no surface past the profile's support angle, nothing that starts in mid-air, bridges of at most 10 mm, chamfers instead of fillets under edges, teardrop or roofed horizontal holes, walls of at least three line widths, clearance between mating parts, and loads along the layers. Line width, layer height, support angle and plate size come from the open project.
- **Designs in parts.** When no way up prints a design without supports, when it is larger than the plate, or when its pieces need different ways up (a box and its lid), the assistant writes one program with up to eight named parts. The slicer builds each part on its own and puts each on the plate as an object of its own, named after it. One card lists the parts with their sizes, and **Discard** takes the whole design away.
- A change rebuilds every part from the one program. A part whose solid comes out the same is left alone, so its painting stays; a part the design no longer has is removed; a new one is added. **Discard** on the card of a change brings the version before it back, removed parts included, where they stood.
- **Flush on the plate, the easiest way up.** The slicer puts every part's lowest face on the plate and lays it another way up when that clearly prints better: nothing flat on the plate as drawn, supports needed where another way up needs none, or standing tall on a narrow face. The card and the result say so, and the assistant is told to draw the part that way up from then on. A T drawn standing on its stem is laid down; a ball stays as it was drawn.
- New objects get a free place beside what is on the plate. Before, they were stacked on top of each other at its centre.
- **Printability check.** Every part is read by the same fixed rules as `get_model_features` as soon as it is on the plate, and the result tells the assistant whether it needs supports as it stands and because of which feature, and counts areas in mid-air, walls thinner than two lines, details finer than one and gaps that may fuse. The card shows the outcome: **Printability check: prints without supports**, or how many parts need them. The assistant is told to change the design, the way up or the split until none are needed, or to say why they remain.

### Longer work in one message

- A message may take 64 requests to the model, up from 32, and an answer 16 tool calls, up from 8. When the limit is reached, the card that says so has a **Continue** button that carries on where the assistant stopped.
- New `edit_model_code` tool: to change a generated model the assistant sends only the pieces of its code that differ, not the whole program again.
- Tool results are smaller where records of earlier runs showed them large: repeated reads of the settings return only what changed, long values are shortened, and a settings search returns its best 12 matches in full.
- Fixed: OpenRouter's aliases that follow a vendor's newest model start with a tilde, and were refused as model names.

The assistant now has 17 tools.

### Known limits

- The printing rules are instructions to the model. Two live requests were made, once each. **A box with a snap-on lid** came back as one program with two named parts, the lid drawn upside down, both printing without supports. **A wall hook** came back lying on its side so that the hook runs along the layers; the assistant read the check's result and changed the design once. Rebuilt and sliced with supports switched on, neither design got any. The same two requests to `deepseek/deepseek-v4.1-flash-1017` gave the same kind of result: one program with two parts for the box, and a hook lying on its side whose round screw holes it changed to teardrops after the check named them. That model took two to four times as long. Two requests with two models are a small sample.
- The way up is judged from a part's faces: what lies flat on the plate, what overhangs and how tall it is. It does not know which face is on show or where the load comes from, and it considers the six axis directions and the slicer's own auto-orient result, nothing in between.
- There is no assembled view of a design in parts and no check that the parts fit each other.
- The v0.9 report of a support missing under a model's tail is still open: it needs the model and the saved change record from the testers.
- The wording of the warnings has not been checked against the print experts' list of messages per feature.
- Nothing was printed. The build was made and run on Windows only, in the dark theme.
- The new Chinese translations have had no native review.

</details>

## v0.9 — 29 November 2026

`Snapmaker_Orca_Windows_v0.9_portable.zip`, 231.2 MB. Commit `6bc417d41d` on `feature/ai-print-assistant-v2`. Changes since v0.8.

### The assistant shows you where things are

- Ask where a setting or tool is, how to do something by hand, or for a guide, and the assistant answers with a **Step by step** card: one step per setting, tool, tab or part of the sidebar, each with a **Show** button. The first step is shown straight away.
- **Show** opens the right page and points at the thing itself. A setting's line glows in the accent colour, slowly brighter and fainter for a few seconds. Anything else gets a soft glow laid over it: a tool's icon in the 3D view, the Prepare or Preview tab, the printer, filament or process preset, the object list, the Slice button. Clicks go straight through the glow.
- An arrow flies from the button you pressed to what it shows, once, along a slightly different curve each time.
- Every setting on a settings card has a small crosshair button that shows where that setting is, in the object's own settings when the change was made there. Settings named on a decision's option get a button each.
- A reply can name a setting, tool, tab or place as a link that shows where it is.
- The Color Mixing section and its **+** button, **Color Mixing Match** and **Flushing volumes** can be shown. Something the assistant has no way to point at is written as a plain step without a button, instead of pointing at whatever is beside it.

### Clearer cards

- One settings card per turn and per object or preset, with the net changes: each setting's name, the old value, the new value, why it changed and what it should do. Values read as in the settings tabs: On and Off, the name of a choice, a number with its unit. The key, what the reason rests on and the slicer's own description are behind a **+** line. Changes the assistant made and undid in the same turn are listed as "Tried and put back".
- Decision cards: each option is a box you select, and nothing is answered until you press **Confirm**. The recommended option starts selected. **Something else** tells the assistant none of them fits.
- When the options are about surfaces of the model, such as where support marks may go, each surface is marked on the model in that option's colour, and selecting an option turns the view to its surface.
- After a turn that sliced the plate twice, a cost card compares the start and the end: print time, filament and printed height. **All the numbers** has the exact figures.

### Costs are measured, not guessed

- Each slice summary has the printed height and the filament volume, and a new slice is compared with the earlier ones. When the printed height drops, meaning part of the model is no longer printed, the assistant is told.
- The assistant slices before it turns supports on or adds modifiers when the plate has no current slice, slices again afterwards, and gives the time before and after instead of calling a cost small or large. Before, it called supports that added 3 h 08 min "a little extra time".

### Supports and modifiers

- Support blockers cover the whole underside that supports would hold up. Tree supports could still reach a spot just outside the blocker, such as the Stanford Bunny's ear.
- Feature modifiers can cover several features, or every feature of a kind, and are fitted to the solid they hold, so they no longer leave hairline strips or add walls inside the part without need.
- Fixed a slicing failure on some gap-fill outlines: "Voronoi cell source index is out of range".
- Two new knowledge entries: what a modifier does to walls, and thin-wall detection with classic walls.

### Other changes

- All the panel's new text is translated into Simplified Chinese.
- For developers: `scripts/ai_assistant` runs scripted conversations with the panel in a window of its own, from prompts or replayed tool calls, and saves a record and pictures of each run.

### Known limits

- Dismiss and New chat remove the whole preview, blockers included. But if the app is closed by force while a preview is pending and you answer **Restore** at the next start, the preview's edits come back as ordinary parts and settings that Dismiss no longer knows about. Delete them in the object list, or answer No to Restore.
- The glow and the arrow have not been checked in the light theme, and nobody has watched the arrow in flight on screen yet: it was checked in recorded runs and still pictures.
- The assistant cannot point at the settings search box, menu items, the dialogs that buttons open, or anything inside a tool's own panel once the tool is open.
- Whether the model picks the new Color Mixing targets on its own has not been tried with a live provider.
- The Chinese translations have had no native review.

## v0.8 — 27 November 2026

`Snapmaker_Orca_Windows_v0.8_portable.zip`, 231.0 MB. Commit `d4094ca537`. This build answers the print experts' review of v0.7.

### Supports and brims decided from measurements

- `get_model_features` now ends with advice, worked out by fixed rules from the model's measured geometry, so the same model gets the same answer on every run. In v0.7 the assistant turned supports on in one run of a model and only asked about them in the next, and guessed from the file name whether a model was a test piece.
- Supports are advised for an overhang past the profile's support threshold that is not a bridge, for a bridge longer than 10 mm, and for an area that starts in mid-air. The threshold is the profile's own: 60° from vertical on the 0.2 mm profiles, which is the experts' figure.
- Supports are kept out of closed cavities, where they cannot be removed. The advice names the cavities, and `add_feature_modifier` can now place a support blocker. In v0.7 the assistant had put supports inside a hollow sphere.
- A brim is advised for a part at least five times taller than its narrowest base, and advised against when first-layer islands are closer than 1 mm or a narrow gap reaches the first layer. In v0.7 the assistant had added a brim to a print-in-place hinge.
- Before supports mark a surface, the assistant asks which face must stay clean: geometry cannot tell which face is the one on show. For the face you choose it turns the object, or adds a support blocker when the overhang is shallow enough to risk.

### Fewer and clearer questions

- New `ask_user` tool. One decision goes on a card: the question, two to four options with what each gains and what each costs, the recommended one first, and **Something else**.
- Switching the edit scope to Object no longer asks. A shared preset is confirmed the first time it is edited in a conversation and switches at once after that. Every switch leaves a line in the chat.
- Replies give the result first, in at most three sentences, then only what you need.
- The assistant replies in the language of your last message, whatever language the app or the settings are in.

### A reason for every change

- Every setting change carries why it was made, what it rests on (a feature of the model, a slicer warning, your request, a knowledge entry, or another change in the same proposal) and the effect expected. A proposal without them is refused, and so is a change that cites a feature that was never detected on the object. The experts had found that the assistant's extra changes made tolerances worse than the defaults.
- Each preview adds a card to the chat listing every changed setting with its old and new value, the reason, the expected effect and the slicer's own description of the setting.
- The wall printing order joins the settings that keep their defaults unless you approve the change. On a hinge, v0.7 had changed it and made the print longer for no gain.
- The rule for feature modifiers is stated both ways. A change wanted for one feature that would otherwise alter the whole object goes into a modifier on that feature. A setting the slicer already applies only where the feature is, such as the overhang speeds or the bridge speed and flow, is changed on the object. The assistant says which it did and why.

### Finding a mis-set value

- Each turn the assistant sees which process and filament settings differ from the system preset underneath, the ones farthest from the preset first, and each filament's nozzle temperature against the range its preset recommends.
- Three customer projects in the review had failed on one such value: a travel speed of 150 mm/s where the profile has 500, a PETG printed below its temperature range, and a support filament that does not suit the model's. The three are in the knowledge base as cases.

### Other changes

- New `reset_layer_heights` operation: it removes an object's variable layer height profile inside the preview, so Dismiss restores it. When a plate cannot be sliced because its objects' layer heights differ, the assistant offers two options: reset the profile, or keep it and move the object to a plate of its own yourself.
- **Settings > Developer tools > Save change record** writes every change the assistant previewed in the conversation to a JSON file of your choosing: settings with their old and new values and reasons, model edits, and whether each preview was applied, dismissed or reverted. Nothing is written or sent otherwise.
- The panel is translated into Simplified Chinese: its 178 labels, cards, buttons and status lines.
- Sending a message scrolls the chat to it.
- A saved API key is found again when the settings file has lost track of it. Another running copy of the slicer could overwrite that file; the key itself stays in the operating system's credential store.

The assistant now has 15 tools.

### Known limits

- The two brim figures, and the 50 mm² from which the assistant asks about a face, are not from the experts' review and need confirming.
- The expected effect on a settings card is the model's expectation, not a measurement.
- Offering the same options whenever the same situation comes up is an instruction to the model; nothing enforces it.
- The Chinese translations have had no native review. Other languages fall back to English, and the text of a tool error is still English.

## v0.7 — 14 November 2026

`Snapmaker_Orca_Windows_v0.7_portable.zip`, 230.9 MB. Commit `f635eab5f4`.

### A tab on the 3D view

- The assistant opens from a small sparkle tab on the right edge of the 3D view. The **Edit > AI assistant** menu entry is gone.
- The tab sits halfway up the edge in Prepare, and above the layer slider in Preview. It widens and takes the accent colour under the mouse, and is hidden while the sidebar is open.
- It is not shown in the assembly view, while variable layer height is being edited, or for SLA printers.

## v0.6 — 14 November 2026

`Snapmaker_Orca_Windows_v0.6_portable.zip`, 230.9 MB. Commit `8a1d784668`.

### Feature detection

- New `get_model_features` tool. Before slicing, it finds the features of an object that a slicer treats specially, with thresholds taken from the object's own settings:
  - on its faces: overhangs graded like the slicer's overhang speed bands, shallow slopes, flat tops, curved surfaces and sharp edges;
  - layer by layer: bed contact, bridges, areas that start in mid-air, thin walls, details finer than a line, small sections, thin plates, vertical holes, cavities and narrow gaps;
  - and horizontal holes, material boundaries, painted regions and text.
- Detection runs in the background. The window stays responsive, the panel shows the elapsed time, and Stop cancels it.
- A report is reused until the object's geometry, its layers or a setting the detectors use changes.
- The assistant reads the features whenever it works on print quality, strength or reliability.

### Feature modifiers

- New `add_feature_modifier` operation: it wraps a detected feature in a modifier volume with settings of its own, either a shape that follows the feature or its bounding box, grown by a margin.
- New `set_modifier_settings` operation: it changes or removes a modifier's settings.
- Objects that have settings modifiers are no longer rejected by the settings tools: each modifier is listed with its settings.

### Expert cases and protected settings

- Twelve new knowledge entries from Snapmaker's print experts. Eleven cover their twelve test models: 3DBenchy, the 30–85° overhang test, the bridging test, a tall thin cylinder, a pokeball with mixed-material support, a fit clearance test, a snap-fit part with threads, small text on a top face, multi-colour text on a side wall, a large flat plate, and the tails and Tang horse models, which share one support recipe. Each gives the features, the settings the expert changed and the recorded verdict. The twelfth lists eighteen process settings whose defaults already print well.
- Those eighteen settings change only with your approval. A card shows each current and proposed value: **Allow** applies the whole proposal, and **Keep the defaults** applies nothing and has the assistant propose the rest without them.
- The assistant never changes printer settings. They stay visible to it as read-only values, so it can tell you which setting to change yourself, and the scope selector no longer lists Global printer.

### Snapmaker AI Gateway

- New provider, listed first and selected by default: Snapmaker's internal gateway, with one personal key for `deepseek-v4-pro`, `deepseek-flash`, `glm-5.3` and `glm-5.3-flash`. The other providers stay available, and a provider saved by an earlier build stays selected.
- The gateway can be reached only from inside the company network. A failed connection says so.

### Fixes

- The cut tool cut objects that were not at the plate's origin in the wrong place, or not at all.
- `search_settings` matched words of its own data, such as "nullable", against nearly every setting. It now matches a setting's key, label, category and description only.
- A tool call no longer fails when a provider sends empty arguments, when text from the slicer is not valid UTF-8, or when its card cannot be built.
- Anthropic no longer rejects a conversation that holds an empty text block.
- Anthropic requests cache the tool definitions, the system prompt and the conversation so far, so each round costs less.
- OpenSCAD's 4 GB memory cap applies on macOS and Linux too.
- Code and tables use the platform's monospace font where Consolas does not exist.
- A knowledge entry read "230 Â°C" instead of "230 °C".

The assistant now has 14 tools.

### Known limits

- The assistant adds a modifier for a feature freely in this version. The experts' review of v0.7 found that its extra changes made tolerances worse; v0.8 and v0.9 narrow when a modifier is made.
- Not checked when this build was made: the gateway, which could not be reached from the machine it was built on; prompt caching against the live API; the memory cap on macOS and Linux, which was not compiled there; and the approval card and background detection in the running application.

## v0.5 — 3 November 2026

`Snapmaker_Orca_Windows_v0.5_portable.zip`, 230.8 MB. Commit `cb43f1cc08`.

### Longer replies

- Every provider now allows up to 64,000 tokens per reply, up from 8,192 (OpenRouter, Anthropic) or 16,384 (DeepSeek, BigModel). All the default models reason by default, and reasoning counts against this limit, so long replies, such as OpenSCAD code, could be cut off before. Replies stream, so the higher limit costs nothing unless a reply uses it.
- A streamed reply can now be 32 MB instead of 2 MB. Each token arrives in its own event of up to about 250 bytes, so the old 2 MB cap was the real limit at roughly 8,000–17,000 tokens.
- While a reply streams, the app copies only the part that has just arrived, instead of the whole reply so far on every update.

### Known limits

- The non-streaming proposal request used by **Settings > Developer tools** still asks DeepSeek and BigModel for at most 16,384 tokens.

## v0.4 — 3 November 2026

`Snapmaker_Orca_Windows_v0.4_portable.zip`, 230.8 MB. Commit `2b24d7797a`.

### Design models with OpenSCAD

- New `generate_model` tool. Ask for a part, such as "Design a phone stand with a cable slot", and the assistant writes OpenSCAD code. The app runs it and puts the model straight on the plate, centred, with its bottom on the bed.
- A card in the chat shows what was made, with a **Discard** button that removes it.
- New `get_model_source` tool. Later messages can change the design ("make it 10 mm taller"). The assistant rebuilds it in place and keeps its position, filament and the object's other parts.
- Claude also receives a rendered picture of the result, so it can check its own work.
- Safety:
  - The code can't read files: `import`, `include`, `use`, `surface`, `file=` and the `dxf_*` forms are rejected.
  - OpenSCAD runs as a separate process in a temporary folder that's deleted afterwards.
  - A build is stopped after 90 seconds. On Windows, memory is capped at 4 GB.
  - Models over 1,000,000 triangles are rejected.
- OpenSCAD 2026.11-RC0 is bundled in the `openscad` folder, with its licence notice, which is why the zip grew by about 65 MB.
- The chat's welcome screen suggests "Design a phone stand with a cable slot".

### More reliable requests

- A reply now times out after 90 seconds with no data, rather than 180 seconds in total. Providers that send keep-alive messages while a request is queued are no longer cut off. A reply can run for up to 30 minutes.
- Busy, overloaded and dropped requests are retried automatically up to three times: HTTP 408, 425, 429, 500, 502–504, 520–524, 529, and connection failures. The app waits as long as the provider's `Retry-After` header asks, or 2, 5 and 15 seconds. It retries only while the reply has shown nothing yet. The status line says "Waiting for *provider* to respond".
- OpenRouter and Anthropic replies can be up to 8,192 tokens, up from 4,096.

The assistant now has 13 tools.

## v0.3 — 3 November 2026

`Snapmaker_Orca_Windows_v0.3_portable.zip`, 164 MB. Commits `9295b707c6` to `f79f8a7b78`. An earlier build from 2 November, before the 2.4.1 merge, is kept as `Snapmaker_Orca_Windows_v0.3_portable.pre-merge.zip`.

### The assistant can slice

- New `slice_plate` tool. The assistant slices the plate the same way **Slice plate** does, including its confirmations, and waits for the result. It then reads the summary, the slicer's print warnings and the G-code checks. If the slice is already up to date, it reuses it. If slicing fails, doesn't start or the plate changes meanwhile, the assistant is told why.
- Every message now carries the slicer's own checks:
  - mesh repair and placement problems for each object;
  - the last validation result and anything blocking a slice;
  - while a slice is current, its warnings.

### Snapmaker knowledge base

- New `search_knowledge` tool. It searches a knowledge base bundled with the app, on your computer, and defaults to the active printer's family.
- The knowledge base includes Snapmaker's U1 print quality corpus, translated to English and merged with the other sources. Where sources disagree, the entry says so. It has 843 entries.

### Asking before switching scope

- New `request_edit_scope` tool. When a change belongs to a different scope, for example a filament setting while **Object** is selected, the assistant explains why. A card in the chat offers **Switch** and **Keep**. The scope changes only when you click **Switch**.

### Other changes

- Editing the project by hand while the assistant works no longer blocks it. Your edit ends the live preview and keeps both sets of changes. The chat shows a "Changed manually" notice, and the assistant reads the project again before its next step.
- The wipe tower preview shows only physical filaments. Mixed filaments no longer add bands in filament 1's colour.
- Based on Snapmaker Orca 2.4.1.
- The Connect web UI is updated to 1.8.5.

The assistant now has 11 tools.

## v0.2 — 28 October 2026

Commit `2d60ae2f6b`.

### DeepSeek

- DeepSeek's own API is now a provider, with `deepseek-flash` as the default model. You can change the model field.
- Thinking is on, and its reasoning is kept across tool rounds and later messages, as DeepSeek requires. Replies can be up to 16,384 tokens.

### Saved settings and keys

- The provider and each provider's model are remembered after a restart.
- API keys are saved for each provider in the operating system's credential store: Windows Credential Manager, macOS Keychain, or Linux Secret Service. They're never written to app preferences or project files. To remove one, clear the key in **Settings** and save.

### Global scopes

- The scope selector now offers **Object**, **Global process**, **Global filament** and **Global printer**.
- The global scopes edit the shared presets directly and don't need an object. They work on an empty plate and with objects the Object scope can't edit.

## v0.1 — 22 October 2026

Commit `065727f3b1`. The first version of the assistant.

### The sidebar

- Open it from **Edit > AI assistant**. It docks on the right and can be resized.
- Replies stream in and support headings, lists, code, quotes, links and tables.
- You can attach up to four PNG or JPEG images per message.
- The **Activity** row groups what the assistant inspected and changed in each reply. Expand it to see each tool call.

### Providers

| Provider | Default model |
| --- | --- |
| OpenRouter (default) | `deepseek/deepseek-v4.1-flash-1017` |
| Anthropic | `claude-sonnet-5-5` |
| BigModel | `glm-5.3-flash` |
| BigModel (Coding Plan) | `glm-5.3-flash` |

### What it can do

- **Read the project.** Every message includes the active plate's objects with stable IDs, names, sizes and positions. You don't need to select anything; if one object is on the plate, the assistant uses it.
- **Change settings.** It can search every editable FFF setting, including walls, infill, supports, temperatures, speeds, cooling, retraction and custom G-code. It changes them in the scope picked in the selector: **Object**, **Process**, **Filament** or **Printer**.
- **Edit models.** It can:
  - move, rotate, scale, mirror and drop objects to the bed;
  - add cubes, cylinders, spheres, cones, tori and wedges;
  - add raised or engraved text;
  - duplicate, delete, rename and split;
  - run boolean operations, cuts and simplification;
  - assign filaments;
  - paint colour, supports, seams and fuzzy skin;
  - create mixed filaments and match colours.
- **Open native tools.** It can open the slicer's own editors and actions, such as the cut, text and painting tools, arrange and orient, for you to use by hand.
- **Read an existing slice.** It can read warnings, time and material estimates and the toolpaths at a given height, and read numbered G-code excerpts.

The assistant has 8 tools.

### Live preview

- Changes appear in the slicer at once, as one combined preview, while the assistant works through the steps.
- **Apply changes** keeps them all. **Dismiss** restores the models, mixed filaments and presets from before the first step. **Revert changes** stays available after you apply.

### Limits in this version

- API keys are kept only until the app closes.
- Replies can be up to 4,096 tokens, or 16,384 for BigModel. A streamed reply can be at most 2 MB.
- A request fails after 180 seconds in total.
- The assistant can't slice or send prints.
