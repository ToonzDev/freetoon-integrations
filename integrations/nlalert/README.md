# NL-Alert — FreeToon Integratie

Port van de ToonStore NL-Alert app naar FreeToon. Haalt actuele NL-Alert meldingen op via de publieke API (`api.public-warning.app/api/v1/providers/nl-alert/alerts`) en filtert optioneel op jouw eigen locatie (breedtegraad/lengtegraad met polygon-check).

## Kenmerken
- **Starttegel**: Toont direct of er een actieve NL-Alert in jouw regio (of heel Nederland) geldt, of het aantal meldingen in de gekozen periode.
- **Detailscherm**:
  - Overzichtelijke lijst van actuele en recente NL-Alerts met datum/tijd, actief/verlopen badge en volledige meldingstekst.
  - Snel schakelen tussen **Mijn regio** (polygon-filter) en **Heel NL**, en aantal dagen (`1d`, `7d`, `30d`).
  - Ingebouwd instellingenscherm om je **Latitude** en **Longitude** in te voeren.
