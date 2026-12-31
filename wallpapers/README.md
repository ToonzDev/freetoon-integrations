# Photos for behind the dim screen

FreeToon (from 1.0.54) shows these photos under **Instellingen > Weergave > Scherm**, tab **Dimscherm**, **Foto achter het dimscherm**. The
Toon fetches the list and the small previews when that window opens, and only the photo that is chosen.

| Folder | What | For |
|---|---|---|
| `1024x600/` | the photo | Toon 2 |
| `800x480/` | the photo | Toon 1 |
| `thumb/` | the preview, 240x141 | both |

`index.json` holds the list, in the order in which the window shows it: `id` (the file name: small letters, digits and `-`,
at most 31), the name in Dutch (`nl`) and English (`en`), and `credit`. At most 40 photos.

**Changing one:** also give it a number `"v":1` in `index.json` (then 2, and so on). The Toon keeps the previews until it
restarts and only fetches one again when that number changes.

**Adding one:** the three files, a line in `index.json` and a line in the table below. Baseline JPEG, not progressive: the
Toon cannot read those. Only photos in the public domain, or our own. The Toon darkens a photo by itself, a light one more
than a dark one.

## Where they come from

NASA and NOAA photos are free to use. They do not endorse FreeToon.

| Photo | Made by | Source |
|---|---|---|
| Whale and calf | NOAA, Hawaiian Islands Humpback Whale National Marine Sanctuary | <https://commons.wikimedia.org/wiki/File:HIHWNMS_-_humpback_and_calf_(28206860216).jpg> |
| Whales | Dave Glickman, NOAA Photo Library (sanc0604) | <https://commons.wikimedia.org/wiki/File:Sanc0604.jpg> |
| Humpback whale | Ed Lyman, NOAA | <https://commons.wikimedia.org/wiki/File:HIHWNMS_upside_down_humpback_whale_(48771005683).jpg> |
| Dolphin | NOAA, Hawaiian Islands Humpback Whale National Marine Sanctuary | <https://commons.wikimedia.org/wiki/File:HIHWNMS_-_Dolphin_(31392265361).jpg> |
| Sea turtle | Nick Zachar, NOAA | <https://commons.wikimedia.org/wiki/File:HIHWNMS_Sea_turtle_(50040736918).jpg> |
| Europe at night | NASA (Mike Fossum) | <https://images.nasa.gov/details/iss029e021987> |
| Aurora | NASA | <https://images.nasa.gov/details/iss058e005282> |
| Sunrise | NASA | <https://images.nasa.gov/details/iss071e439624> |
| Sunset | NASA (Chris Williams) | <https://images.nasa.gov/details/iss074e0046371> |
| The Bahamas | NASA | <https://images.nasa.gov/details/iss071e449837> |
| Himalayas | NASA | <https://images.nasa.gov/details/iss069e003192> |
| Earth and Moon | NASA | <https://images.nasa.gov/details/art002e021278> |
| Saturn | NASA/JPL/Space Science Institute | <https://images.nasa.gov/details/PIA06193> |
| Andromeda | NASA/JPL/California Institute of Technology | <https://images.nasa.gov/details/PIA04921> |
| Carina Nebula | NASA, ESA, CSA, STScI | <https://images.nasa.gov/details/carina_nebula> |
