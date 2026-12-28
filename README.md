# module-ui

> **Beta.** MealKit is in beta: interfaces may still change between minor versions.

MealKit engine module `ui` (`module.txt`, `type engine`). The engine repository vendors a locked copy in `modules/<name>/` (`modules.lock`, `tools\module.ps1 engine`); a game adds it to its own `modules/` with the engine's `tools\module.ps1 add <name>[@version]`.

This version needs engine 0.9.68: MkUI 0.30 and MkRender 0.27 in `third_party`, which draw `backdropBlur`, `blur` and atlases of several pages, and `Input::fingers`, `dpi` and `device`. `at dpi`, `at width` and `at device` lines look at what the window reports, or at `System::setDisplay`; `System::wantsFinger` tells which fingers are on a widget. Text inputs have a caret, a selection, the clipboard and undo; numbers, dates and plurals follow the string table's language; `setTextScale`, `setReducedMotion`, `setHighContrast` and `setScreenReader` are what the player's settings set; `runtime()` is the mkui system itself for the rest. The optional action `ui.stick` (Axis2) turns `radialPick` wheels. `<action:name>` in a text shows the player's own binding from `input::Actions`; the optional action `ui.pick` picks up a `drag` node that is a button too; `System::setSafeArea` and `setSafeMargin` set what a notch or a TV covers (the game sets them).

Working on it: clone it beside `MealKit` and build the engine with `tools\module.ps1 engine local on <name>`, then tag a version and `tools\module.ps1 engine bump`. MIT license.
