# PostNL Pakketten (FreeToon Marketplace)

Volg inkomende en verstuurde PostNL-pakketten op FreeToon via uw Mijn PostNL-account.

## Bestanden
- `postnl_daemon.c` — companion daemon (`freetoon-app-postnl`), roept `postnl.sh` aan, schrijft `/mnt/data/integrations/postnl/state.json`, werkt de tegel bij via `:10081/api/v1/marketplace/apps/postnl/state` en verstuurt optioneel `/api/notify` pop-ups.
- `postnl.sh` — haalt via Akamai Identity Cloud / Janrain Capture + GraphQL + Track & Trace de pakketten op naar `/tmp/postnl/POSTNL-Inbox.json`.
- `screen_postnl.c` — LVGL-scherm (`postnl_ui.so`) met tabbladen voor Ontvangen/Verstuurd en instellingen (e-mail, wachtwoord, interval, historie en eigen pakketnaam).
