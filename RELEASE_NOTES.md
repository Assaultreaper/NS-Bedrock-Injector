# MC Addon Injector v1.0.0

First release of **MC Addon Injector** — a fast LAN `.mcaddon` / `.mcpack` / `.zip` installer for **Minecraft: Bedrock Edition** (`0100D71004694000`) on Nintendo Switch (Atmosphère CFW).

### Highlights
- **Single-file LAN upload + on-console extraction**: drag & drop `.mcaddon`, `.mcpack`, or `.zip` in your PC/phone browser (`http://<switch-ip>:8080`) — extracts directly into Minecraft's Account Save (`games/com.mojang/...`) without MTP small-file bottlenecks or full save dump/restore cycles.
- **Native 1280×720 Switch GUI** + responsive dark **Web UI**, both with live **RU / EN** language switching (`L` button on Switch or header toggle in browser).
- **Smart Bedrock pack detection**: supports flat/foldered `.mcpack`, multi-pack `.mcaddon`, nested `.mcpack` inside `.mcaddon`, JSONC `manifest.json` with comments/BOM, `.lang` name resolution, and automatic routing to `resource_packs`, `behavior_packs`, `skin_packs`, `world_templates` (plus optional `development_*_packs`).
- **Save-safety protections**: dynamic save layout validation, pre-flight free-space check, periodic Horizon OS journal commits (`fsdevCommitDevice` every 150 files / 8 MB), HOME-button & exit lock during writes, Zip Slip protection, and optional SD backups before overwrite/delete.

### Installation
1. Copy `MCAddonInjector.nro` to `sdmc:/switch/MCAddonInjector/MCAddonInjector.nro`.
2. Close Minecraft and launch Homebrew Menu via **Title Takeover** (hold **`R`** while starting any game).
3. Open **MC Addon Injector** and visit the displayed URL in your browser.
