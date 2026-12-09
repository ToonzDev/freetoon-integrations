# Daikin Airco — FreeToon Integratie

Port van de ToonStore Daikin app naar FreeToon. Bedient tot 4 Daikin airconditioners direct via de lokale Daikin WiFi HTTP API (`/aircon/get_control_info`, `/aircon/get_sensor_info`, `/aircon/set_control_info`).

## Kenmerken
- **Starttegel**: Toont actuele binnentemperatuur en modus/doeltemperatuur van de geselecteerde unit.
- **Detailscherm (`daikin_ui.so`)**:
  - Wissel tussen maximaal 4 Daikin-units.
  - Aan/Uit, Modus (`Auto`, `Koelen`, `Verwarmen`, `Drogen`, `Ventileren`), Doeltemperatuur (`+/- 0.5°`), Ventilatorsnelheid (`Auto`, `Stil`, `1–5`) en Swing (`Uit`, `Vert`, `Horiz`, `Beide`).
  - Ingebouwd instellingenscherm voor naam en IP-adres per unit.
