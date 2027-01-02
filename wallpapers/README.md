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

`cats` holds the categories, at most 24 (up to six fit side by side, with more the tabs scroll sideways): `id` (at most 15 letters) and the name on the tab in Dutch and English (at most about 10
letters, else it does not fit). FreeToon (from 1.0.55) gives each one a tab, in this order. A category without photos has no tab; a
photo without a category is under "Overig". Put a new photo at the end of
the list: 1.0.54 then keeps showing the same first 40. That version reads only the first 16 KB of `index.json`, 1.0.55 reads 64 KB.

**Changing one:** also give it a number `"v":1` in `index.json` (then 2, and so on). The Toon keeps the previews until it
restarts and only fetches one again when that number changes.

**Removing one:** delete the three files and its line in `index.json` (no comma after the last line). A Toon that shows it
keeps its own copy.

**Adding one:** the three files, a line in `index.json` and a line in the table below. Baseline JPEG, not progressive: the
Toon cannot read those. Only photos in the public domain, or our own. The Toon darkens a photo by itself, a light one more
than a dark one.

## Where they come from

Photos by NASA, NOAA and the National Park Service (NPS) are in the public domain, StockSnap photos are CC0 (free, no
conditions). The Unsplash and Pixabay photos are old ones, from before those sites changed their licence (Unsplash June 2017,
Pixabay January 2019); they were CC0 then and come from Wikimedia Commons. Do not add newer photos of those two sites or of
Pexels: their licence does not allow a collection like this. None of the makers endorse FreeToon.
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
| Misty valley | Carmine De Fazio, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Forest_under_fog_(Unsplash).jpg> |
| Firs in the fog | Thomas Griesbeck, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Heavy_fog_above_a_forest_(Unsplash).jpg> |
| Fog in the valley | Ted Moravec, Wikimedia Commons (CC0) | <https://commons.wikimedia.org/wiki/File:Fog_in_the_valley_(51740597094).jpg> |
| Beech forest | Gerda Arendt, Wikimedia Commons (CC0) | <https://commons.wikimedia.org/wiki/File:Harburger_Berge,_beech_forest_trail.jpg> |
| Evening forest | Gerda Arendt, Wikimedia Commons (CC0) | <https://commons.wikimedia.org/wiki/File:Ehrenbach,_beech_forest_towards_sunset.jpg> |
| Vierhouten forest | Agnes Monkelbaan, Wikimedia Commons (CC0) | <https://commons.wikimedia.org/wiki/File:Vierhouterbos_(Staatsbosbeheer)_Beukenbos.jpg> |
| Forest tulips | Ales Krivec, StockSnap (CC0) | <https://stocksnap.io/photo/orange-tulips-5FS7RIUMKC> |
| Two-tone tulips | Travel Photographer, StockSnap (CC0) | <https://stocksnap.io/photo/tulips-background-2CFDY9IEOX> |
| Orange tulips | Leigh Kendell, StockSnap (CC0) | <https://stocksnap.io/photo/orange-tulips-BE8B709693> |
| Purple tulips | Nature's Beauty, StockSnap (CC0) | <https://stocksnap.io/photo/tulips-background-SYPQOHVYRI> |
| Salmon tulips | Charles Perrault, StockSnap (CC0) | <https://stocksnap.io/photo/tulips-flowers-B0BZ5UZMCA> |
| Tulip field | Daria Nepriakhina, StockSnap (CC0) | <https://stocksnap.io/photo/red-tulips-EA58E584E3> |
| Elk | Burst, StockSnap (CC0) | <https://stocksnap.io/photo/deer-grass-D7FP9XGAVB> |
| Junco | World Wildlife, StockSnap (CC0) | <https://stocksnap.io/photo/bird-leaves-AB6A5G88IP> |
| Fallow deer | Ian Livesey, StockSnap (CC0) | <https://stocksnap.io/photo/deer-nature-R6CKL5OCVW> |
| Arctic wolf | Steve, StockSnap (CC0) | <https://stocksnap.io/photo/animal-wolf-AFUKKEBFK8> |
| Shark | George Desipris, StockSnap (CC0) | <https://stocksnap.io/photo/shark-sea-UKZCDUVYZS> |
| Lion | IanZA, StockSnap (CC0) | <https://stocksnap.io/photo/old-age-U3QKXPAPGO> |
| Autumn evening | Flo Dahm, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-leaves-VWCAICDB8W> |
| Forest leaves | Tricia Gray, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-leaves-XWSMYG08PF> |
| Maple leaves | Mary, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-leaves-FDXN0MENSV> |
| Autumn leaves | Kelly Ishmael, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-leaves-D4RLLD21BD> |
| Red leaves | Seacoast Sage, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-leaves-8HO7QT2MFH> |
| Leaves up close | Nature Backgrounds, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-leaves-TASW0BHYNY> |
| Yellow branches | Free Nature Stock, StockSnap (CC0) | <https://stocksnap.io/photo/autumn-leaves-ERLOYQJPG3> |
| Morning lake | Bonnie Moreland, StockSnap (CC0) | <https://stocksnap.io/photo/mountains-lake-WL4Q1JLUDJ> |
| Clouds in the lake | Bonnie Moreland, StockSnap (CC0) | <https://stocksnap.io/photo/mountains-lake-KDQNVQNBYD> |
| Blue lake | Jeff Hollett, StockSnap (CC0) | <https://stocksnap.io/photo/mountain-lake-SSZXICHOWS> |
| Alpine lake | Aukje Leermakers, StockSnap (CC0) | <https://stocksnap.io/photo/mountain-lake-5IGV8IZMBT> |
| Lake and clouds | JJ Skys the Limit, StockSnap (CC0) | <https://stocksnap.io/photo/mountain-lake-3YGWIZHAHQ> |
| On the shore | Bonnie Moreland, StockSnap (CC0) | <https://stocksnap.io/photo/mountain-lake-3CWQIJYYGY> |
| Purple evening | Bonnie Moreland, StockSnap (CC0) | <https://stocksnap.io/photo/mountains-lake-02W7LHFJJ9> |
| Clear lake | Matt Bango, StockSnap (CC0) | <https://stocksnap.io/photo/mountains-lake-3C5NLBSRKD> |
| Mirror lake | Burst, StockSnap (CC0) | <https://stocksnap.io/photo/mountains-lake-SYEHDT1RGK> |
| Evening glow | Bonnie Moreland, StockSnap (CC0) | <https://stocksnap.io/photo/mountains-lake-LWLQMM5WID> |
| White mountain | Will Holland, StockSnap (CC0) | <https://stocksnap.io/photo/mountains-lake-A9B4DB5AF8> |
| Birthday cake | Freestocks.org, StockSnap (CC0) | <https://stocksnap.io/photo/events-birthday-7XQHYBOHLC> |
| Happy birthday | Stephanie McCabe, StockSnap (CC0) | <https://stocksnap.io/photo/food-eat-U03L2OTSU3> |
| Bundt cake | Markus Spiske, StockSnap (CC0) | <https://stocksnap.io/photo/food-eat-HBEB1P15KA> |
| Balloons | Fernando Arcos, StockSnap (CC0) | <https://stocksnap.io/photo/balloons-party-DNWA3H3LCU> |
| Purple balloons | spemone, StockSnap (CC0) | <https://stocksnap.io/photo/balloon-colorful-LKSL191V5M> |
| Pink balloons | spemone, StockSnap (CC0) | <https://stocksnap.io/photo/balloon-colorful-B3WZ460ZPB> |
| Beach evening | Ken Cooper, StockSnap (CC0) | <https://stocksnap.io/photo/beach-sunset-AMXMQQWNQJ> |
| Beach and sea | Ben Warren, StockSnap (CC0) | <https://stocksnap.io/photo/beach-sand-MAL3ZLU54C> |
| Sun in the sea | Savvas Stavrinos, StockSnap (CC0) | <https://stocksnap.io/photo/sunset-beach-NBETT9PEZG> |
| Rocky coast | Nick Karvounis, StockSnap (CC0) | <https://stocksnap.io/photo/beach-shore-ISJPOX8JCR> |
| Seagulls | frank mckenna, StockSnap (CC0) | <https://stocksnap.io/photo/nature-beach-DI64TAJTIS> |
| Dune path | Alice Donovan Rouse, StockSnap (CC0) | <https://stocksnap.io/photo/beach-sand-2PT5PZPXLH> |
| Vegetables | Webvilla, StockSnap (CC0) | <https://stocksnap.io/photo/food-cuttingboard-A535FDBB21> |
| Coffee beans | Negative Space, StockSnap (CC0) | <https://stocksnap.io/photo/coffeebeans-food-ZE89VTEJ5G> |
| Tomatoes | Sven Scheuermeier, StockSnap (CC0) | <https://stocksnap.io/photo/vegetables-food-9XFUIPUXDB> |
| Strawberries | Suzy Hazelwood, StockSnap (CC0) | <https://stocksnap.io/photo/strawberry-food-PROXEBKRSP> |
| At the market | Lukas Budimaier, StockSnap (CC0) | <https://stocksnap.io/photo/food-fruits-AWJD4WV6W1> |
| Fresh berries | Artur Rutkowski, StockSnap (CC0) | <https://stocksnap.io/photo/food-eat-3VLGQNBZP2> |
| Alpine meadow | eberhard grossgasteiger, StockSnap (CC0) | <https://stocksnap.io/photo/summer-meadow-WV8DCJSIQV> |
| Lemonade | Tim Sullivan, StockSnap (CC0) | <https://stocksnap.io/photo/summer-cocktail-HGO20PXZVV> |
| Summer field | Bonnie Moreland, StockSnap (CC0) | <https://stocksnap.io/photo/summer-meadow-S1U6OAIZZK> |
| Tree on the hill | Lucas Allmann, StockSnap (CC0) | <https://stocksnap.io/photo/summer-tree-B8L8N0QL3X> |
| At the jetty | Karol Dach, StockSnap (CC0) | <https://stocksnap.io/photo/summer-outdoor-VRUVWGZZDA> |
| Dandelion | Alexandr Baranets, StockSnap (CC0) | <https://stocksnap.io/photo/summer-nature-D88CEMFAAJ> |
| Snowy mountain | Alberto Restifo, StockSnap (CC0) | <https://stocksnap.io/photo/winter-snow-T029I4W7XV> |
| Winter lane | Ali Inay, StockSnap (CC0) | <https://stocksnap.io/photo/winter-snow-30A8EFE302> |
| Snowy trees | Leeroy, StockSnap (CC0) | <https://stocksnap.io/photo/winter-snow-4552A3A540> |
| Winter night | Markus Spiske, StockSnap (CC0) | <https://stocksnap.io/photo/winter-snow-3930F0C950> |
| Cabin in the snow | Khürt Williams, StockSnap (CC0) | <https://stocksnap.io/photo/winter-snow-5PP2661Z0P> |
| Winter morning | Mary, StockSnap (CC0) | <https://stocksnap.io/photo/winter-snow-DDP25FECQG> |
| Soft blossom | Joshua Reddekopp, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Bunches-blossom-spring_(Unsplash).jpg> |
| Pink blossom | Markus Clemens, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Blossom-austria-spring_(Unsplash).jpg> |
| White blossom | Claudio Testa, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Spring_Blossom_(Unsplash).jpg> |
| Blossom branch | LoggaWiggler, Pixabay (CC0) | <https://commons.wikimedia.org/wiki/File:Cherry_Blossom.jpg> |
| Spring sun | Larisa Koshkina, Pixabay (CC0) | <https://commons.wikimedia.org/wiki/File:Spring_with_Flowers.jpg> |
| Crocuses | cocoparisienne, Pixabay (CC0) | <https://commons.wikimedia.org/wiki/File:Pexels-pixabay-59992.jpg> |
| Daffodil | claude05alleva, Pixabay (CC0) | <https://commons.wikimedia.org/wiki/File:Flowers-291871.jpg> |
| Evening city | chuttersnap, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Golden_city_skyline_(Unsplash).jpg> |
| San Francisco | Sebastien Gabriel, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:San_Francisco_skyline_(Unsplash).jpg> |
| New York | Anthony DELANOIX, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Beautiful_NYC_skyline_(Unsplash).jpg> |
| City at night | Kyle Sudu, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:City_at_Night_(Unsplash).jpg> |
| City harbour | Zoltan Kovacs, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:City_from_docks_at_night_(Unsplash).jpg> |
| Bridge at night | Will Langenberg, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Bridge_Nightfall_City_Skyline_(Unsplash).jpg> |
| Circuit board | Jens P. Raak, Pixabay (CC0) | <https://commons.wikimedia.org/wiki/File:An%C3%A1lise_de_circuitos.jpg> |
| Processor | blickpixel, Pixabay (CC0) | <https://commons.wikimedia.org/wiki/File:Cpu_1.jpg> |
| Program code | Markus Spiske, Unsplash (CC0) | <https://commons.wikimedia.org/wiki/File:Code_on_computer_monitor_(Unsplash).jpg> |
