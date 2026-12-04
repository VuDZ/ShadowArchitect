# Shadow Architect

Shadow Architect is a single-player Satisfactory mod for laying out factories with persistent holograms. Use the stock Build Gun to place plans and keep them in your save as you develop the factory.

[Русский](readme.ru.md)

## Features

- **Planning mode.** Press F8 to place Blueprints, foundations, production machines, conveyor parts, and pipes as plans. Use Zoop to plan a row of foundations in one action. F7 captures the current Blueprint in either mode. Planning uses no construction materials.
- **Conveyors and pipes.** Place a splitter or merger on a foundation, then plan belts between free inputs and outputs on built structures or planned conveyor junctions. Belt plans preserve curves and show travel direction. Pipe plans preserve bends and connections on both sides of a floor hole. Snap pipes to open ports and place a junction on a straight section of planned pipe.
- **Display modes.** Switch between Ghost, Wireframe, and Footprint. Hide all plans when you want a clear view of the factory.
- **Alignment.** Snap foundations and pipe floor holes to built or planned foundations. Snap Blueprints to supported planned roofs and slabs, see overlaps while placing, and use guides for roof height and adjacent foundations.
- **Editing.** Pick plans under the crosshair, highlight the selected plan, move or delete it, and clear visible plans with confirmation. The F6 menu and configurable keybindings give access to these actions.
- **Build from a plan.** Reopen a verified Blueprint in the stock Build Gun at its saved pose and confirm construction with the game's usual placement and material checks.
- **Save persistence and languages.** Saved projections can be viewed after their source Blueprints are renamed or removed. The interface follows the game's language and includes English and Russian.

## Install and run

The mod requires Windows Steam, Satisfactory build **CL 523335 or newer**, and **SML 3.12.1**. Extract the Windows package into `<game>/FactoryGame/Mods/GameFeatures/ShadowArchitect/` alongside SML, with `ShadowArchitect.uplugin` at the root of the mod directory. Open a single-player world and look for **Ready** in chat.

## Controls

Press **F8** to toggle planning mode, **F6** to open the menu for the plan under the crosshair, and **Ctrl+Shift+G** to cycle display modes. Change bindings in **Settings → Keybindings → Shadow Architect**.

## What you can build from a plan

Choose a **Blueprint** from the in-game Blueprint library and place its plan with F7 or with the Build action in Planning Mode. When you are ready to build it, turn off Planning Mode, aim at that projection, press F6, and choose **Open build preview**. Use the usual Build action to confirm at the saved position. The Blueprint must still match its source in the library. The game checks placement and costs for the whole Blueprint, including its transport parts.

Plans created directly from building recipes are visual guides. This includes individual foundations, Zoop rows, production machines, belts, splitters, mergers, pipes, pipe floor holes and pipe junctions. Turn off Planning Mode and build these manually with the corresponding Build Gun recipes. Their planned connections show where to build the network.

Keep a separate save before disabling the mod. Saving with the mod disabled can discard plans from that slot. [Save compatibility checks](docs/save-compatibility.md)

## Build from source

1. Set up the SML 3.12.1 Starter Project with Unreal Engine 5.6.1-CSS and the matching Wwise integration. [Starter Project](https://github.com/satisfactorymodding/SatisfactoryModLoader/tree/v3.12.1)
2. Copy or link `src/ShadowArchitect` into `<Starter>/Mods/GameFeatures/ShadowArchitect/`. Generate project files and build `FactoryGame` for **Development Editor | Win64**. [Localization build](docs/localization.md)
3. Package **Shadow Architect** for Windows with Alpakit. For a local install, use **Alpakit Dev → Copy to Game Path**. For an archive, use **Alpakit Release** and take the Windows ZIP from `<Starter>/Saved/ArchivedPlugins/ShadowArchitect/`.

## License

Original Shadow Architect code and assets are released under the [MIT license](LICENSE). See the [third-party notices](THIRD_PARTY_NOTICES.md) for the game assets, screenshots and dependencies. Include both files when distributing the Windows package.

[Architecture](docs/architecture.md) · [0.3.3 test plan](docs/test-plan.md) · [Testing in the Steam client](docs/background-testing.md) · [Task archive](docs/tasks/archive/README.md)
