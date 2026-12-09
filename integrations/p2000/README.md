# P2000 Meldingen — FreeToon Integratie

Port van de ToonStore P2000 app naar FreeToon. Haalt actuele 112/P2000-meldingen op via standaard RSS-feeds (`sirenes.app` of `alarmeringen.nl`) voor heel Nederland of een gekozen gemeente/woonplaats.

## Kenmerken
- **Starttegel**: Toont het tijdstip en de samenvatting van de meest recente P2000-melding.
- **Detailscherm (`p2000_ui.so`)**:
  - Overzichtelijke lijst met kleurcodering voor Brandweer, Ambulance en Politie.
  - Schakel tussen **Sirenes.app** en **Alarmeringen.nl**, en stel een **Gemeente / Woonplaats** in (leeg = heel Nederland).
  - Optionele meldingen (Inbox / popup via `/api/notify`) aan/uit te zetten in het scherm.
