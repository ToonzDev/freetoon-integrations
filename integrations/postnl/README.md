# PostNL Pakketten (FreeToon Marketplace)

Volg inkomende en verstuurde PostNL-pakketten en inkomende DHL-pakketten op FreeToon via uw Mijn PostNL- en Mijn DHL-account, van elk maximaal twee (vanaf 1.2.0). De pakketten van alle accounts staan samen in de lijst.

De accounts en opties stelt u in op de FreeToon-webpagina `http://<Toon>:10081/postnl` (het tweede PostNL- en DHL-account alleen daar; vanaf FreeToon 1.0.34). Op de Toon zelf kunt u het eerste account en de opties wijzigen.

In `postnl.conf` staat account 1 onder `username=` / `password=` en `dhl_username=` / `dhl_password=`, account 2 onder `username2=` / `password2=` en `dhl_username2=` / `dhl_password2=`. Elk tweede account werkt in een eigen map (`/tmp/postnl/2`) voor cookies, het PostNL-vernieuwingstoken en de opgehaalde gegevens.

## Bestanden
- `postnl_daemon.c` — companion daemon (`freetoon-app-postnl`), roept `postnl.sh` aan, schrijft `/mnt/data/integrations/postnl/state.json`, werkt de tegel bij via `:10081/api/v1/marketplace/apps/postnl/state` en verstuurt optioneel `/api/notify` pop-ups.
- `postnl.sh` — haalt via Akamai Identity Cloud / Janrain Capture + GraphQL + Track & Trace de pakketten op naar `/tmp/postnl/POSTNL-Inbox.json`.
- `screen_postnl.c` — LVGL-scherm (`postnl_ui.so`) met tabbladen voor Ontvangen/Verstuurd en instellingen (e-mail, wachtwoord, interval, historie en eigen pakketnaam).
