# freetoon-integrations

Official community integrations repository and package catalog for FreeToon (`freetoon-lvgl`).

## Directory Structure

```text
freetoon-integrations/
├── catalog/
│   └── index.json             # Marketplace index fetched by FreeToon
├── packages/                  # Downloadable .tgz distribution archives
│   ├── temperaturelogger.tgz
│   └── crypto.tgz
├── integrations/              # Source folders for each integration
│   ├── temperaturelogger/
│   └── crypto/
└── scripts/
    └── package.sh             # Packages all integrations into packages/*.tgz
```

## Available Integrations

| ID | Name | Version | Description |
|---|---|---|---|
| `temperaturelogger` | Temperature Logger | 1.0.0 | 24-uurs temperatuurlogger met grafiek (kamer, setpoint, buiten). |
| `crypto` | Crypto Tracker | 1.0.0 | Live crypto koersen en 24h verandering via CoinGecko API. |

## Adding an Integration

1. Create a new folder under `integrations/<id>/`.
2. Add a `manifest.json` describing the integration, its binary, tile settings, and optional detail screen.
3. Run `./scripts/package.sh` to produce `packages/<id>.tgz`.
4. Add the entry to `catalog/index.json`, with a `category` (see below).
5. Submit a pull request.

### Category

Every catalog entry has a `category`. The Marktplaats window in FreeToon groups the apps by it. One of:

| `category` | FreeToon shows (NL) | For |
|---|---|---|
| `home` | Slim huis | Controlling and linking devices in the house: Home Assistant, Domoticz, Matter, a doorbell |
| `climate` | Klimaat & energie | Heating, cooling, ventilation, solar panels, temperature logs |
| `info` | Nieuws & info | News, traffic, trains, alerts, parcels, calendar |
| `leisure` | Vrije tijd | Music, games, hobby, chat |
| `money` | Geld | Prices and stocks |

An entry without a `category`, or with another word, is shown under "Overige" (other). Put `category` before `url` and keep the entry readable; an older FreeToon ignores the field.

### An app that draws its own tile

An app can bring a small library that draws its tile on the home screen, and a block for the dim screen. How to make one, with an example: [plugin-sdk](https://github.com/ToonzDev/freetoon-lvgl/tree/main/plugin-sdk) in the FreeToon repository.

- The libraries `<id>_tile.toon1.so` and `<id>_tile.toon2.so` go in `integrations/<id>/`, next to `manifest.json`. `make package` of the plugin-sdk builds both. Put your source in `integrations/<id>/tile/`.
- **Only a tile, no program:** leave out `binary` in `manifest.json`. `scripts/package.sh` then only makes the package. Such an app needs `"min_toonui": "1.0.55"` in the catalog, because an older FreeToon refuses an app without a program. With only a block for the dim screen: `"1.0.56"`.
- In the catalog: `"own_tile": "home"`, `"dim"` or `"home,dim"`, whatever the app brings. FreeToon 1.0.56 and later then show the label "Eigen tegel" and say in the Info window how to add the tile. An older FreeToon ignores the field.

An app for one kind of Toon has `"only_toon": "1"` or `"2"` (also in its `manifest.json`: `scripts/package.sh` then skips the Toon 1 build). FreeToon 1.0.53 and later show "Vereist Toon 2" on the other Toon; an older FreeToon ignores the field.

