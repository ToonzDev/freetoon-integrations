# Photos for behind the dim screen

FreeToon (from 1.0.54) shows these photos under **Instellingen > Weergave > Scherm**, tab **Dimscherm**, **Foto achter het dimscherm**. The
Toon fetches the list and the small previews when that window opens, and only the photo that is chosen.

| Folder | What | For |
|---|---|---|
| `1024x600/` | the photo | Toon 2 |
| `800x480/` | the photo | Toon 1 |
| `thumb/` | the preview, 240x141 | both |

`index.json` holds the list, in the order in which the window shows it: `id` (the file name: small letters, digits and `-`,
at most 31), the category (`cat`), the name in Dutch (`nl`) and English (`en`), and `credit`. At most 200 photos; FreeToon 1.0.54
shows the first 40.

`cats` holds the categories, at most 16 (up to six fit side by side, with more the tabs scroll sideways): `id` (at most 15 letters) and the name on the tab in Dutch and English (at most about 10
letters, else it does not fit). FreeToon (from 1.0.55) gives each one a tab, in this order. A category without photos has no tab; a
photo without a category is under "Overig". Put a new photo in the list after the others of its category.

**Changing one:** also give it a number `"v":1` in `index.json` (then 2, and so on). The Toon keeps the previews until it
restarts and only fetches one again when that number changes.

**Removing one:** delete the three files and its line in `index.json` (no comma after the last line). A Toon that shows it
keeps its own copy.

**Adding one:** the three files, a line in `index.json` and a line in the table below. Baseline JPEG, not progressive: the
Toon cannot read those. Only photos in the public domain, or our own. The Toon darkens a photo by itself, a light one more
than a dark one.

## Where they come from

Photos by NASA, NOAA and the National Park Service (NPS) are in the public domain, StockSnap photos are CC0 (free, no
conditions). None of them endorse FreeToon.
The paintings are so old that they are in the public domain; they are cut to the shape of the screen.

| Photo | Made by | Source |
|---|---|---|
| Whale and calf | NOAA, Hawaiian Islands Humpback Whale National Marine Sanctuary | <https://commons.wikimedia.org/wiki/File:HIHWNMS_-_humpback_and_calf_(28206860216).jpg> |
| Humpback whale | Ed Lyman, NOAA | <https://commons.wikimedia.org/wiki/File:HIHWNMS_upside_down_humpback_whale_(48771005683).jpg> |
| Sea turtle | Nick Zachar, NOAA | <https://commons.wikimedia.org/wiki/File:HIHWNMS_Sea_turtle_(50040736918).jpg> |
| Snowy egret | NASA | <https://images.nasa.gov/details/KSC-20190925-PH-GEB01_0013> |
| Osprey | NASA | <https://images.nasa.gov/details/KSC-20190925-PH-GEB01_0006> |
| Roseate spoonbill | NASA | <https://images.nasa.gov/details/KSC-2009-1988> |
| Autumn forest | Mary, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-forest-2CH3OLNYOZ> |
| Waterfall | Little Visuals, StockSnap (CC0) | <https://stocksnap.io/photo/waterfall-river-0918E4B436> |
| Green gorge | Nathan Anderson, StockSnap (CC0) | <https://stocksnap.io/photo/waterfalls-river-GDL223DOEH> |
| Lavender field | Bonnie Moreland, StockSnap (CC0) | <https://stocksnap.io/photo/purple-flowers-REQVXIRRCL> |
| Sun over the sea | NASA | <https://images.nasa.gov/details/KSC-20200715-PH-JBS01_0019> |
| Milky Way | Joshua Tree National Park (NPS) | <https://commons.wikimedia.org/wiki/File:Milky_Way_Galaxy_of_Joshua_Tree_(18202055872).jpg> |
| Starry sky | Patrick Myers, NPS | <https://commons.wikimedia.org/wiki/File:Milky_Way_over_dunes_in_Great_Sand_Dunes_National_Park,_Colorado,_United_States.jpg> |
| Europe at night | NASA (Mike Fossum) | <https://images.nasa.gov/details/iss029e021987> |
| Sunrise | NASA | <https://images.nasa.gov/details/iss071e439624> |
| Sunset | NASA (Chris Williams) | <https://images.nasa.gov/details/iss074e0046371> |
| The Bahamas | NASA | <https://images.nasa.gov/details/iss071e449837> |
| Himalayas | NASA | <https://images.nasa.gov/details/iss069e003192> |
| Earth and Moon | NASA | <https://images.nasa.gov/details/art002e021278> |
| Saturn | NASA/JPL/Space Science Institute | <https://images.nasa.gov/details/PIA06193> |
| Andromeda | NASA/JPL/California Institute of Technology | <https://images.nasa.gov/details/PIA04921> |
| Carina Nebula | NASA, ESA, CSA, STScI | <https://images.nasa.gov/details/carina_nebula> |
| The Night Watch | Rembrandt van Rijn, 1642 | <https://commons.wikimedia.org/wiki/File:La_ronda_de_noche,_por_Rembrandt_van_Rijn.jpg> |
| Girl with a Pearl Earring | Johannes Vermeer, about 1665 | <https://commons.wikimedia.org/wiki/File:1665_Girl_with_a_Pearl_Earring.jpg> |
| View of Delft | Johannes Vermeer, about 1661 | <https://commons.wikimedia.org/wiki/File:Vermeer-view-of-delft.jpg> |
| Windmill at Wijk | Jacob van Ruisdael, about 1670 | <https://commons.wikimedia.org/wiki/File:The_Windmill_at_Wijk_bij_Duurstede_1670_Ruisdael.jpg> |
| The Starry Night | Vincent van Gogh, 1889 | <https://commons.wikimedia.org/wiki/File:Van_Gogh_-_Starry_Night_-_Google_Art_Project.jpg> |
| The Great Wave | Katsushika Hokusai, about 1831 | <https://commons.wikimedia.org/wiki/File:Great_Wave_off_Kanagawa2.jpg> |
