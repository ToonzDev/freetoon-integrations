# ToonChat (FreeToon E2EE Messenger)

End-to-end versleutelde tekstberichten tussen Toons via een lichte VM-relay (`158.178.156.110`).

## Beveiliging & Privacy-by-Design
- **E2EE-cryptografie (Monocypher):** Elke Toon genereert lokaal een **Ed25519** (signeren) en **X25519** (sleuteluitwisseling) sleutelpaar (`/mnt/data/integrations-data/toonchat/identity.key`, mode `0600`).
- **Je chat-id blijft bij opnieuw installeren:** sleutel, instellingen, contacten en berichten staan in `/mnt/data/integrations-data/toonchat/`, die bij verwijderen blijft staan (tot en met 1.0.4 stonden ze in de app-map; 1.0.5 verplaatst ze bij de eerste start). Bij Verwijderen in de Marketplace kun je ze ook laten wissen.
- **Gesprek verwijderen:** houd een gesprek in de lijst links ingedrukt. De berichten worden gewist; een geblokkeerd contact blijft in de lijst, zodat de blokkade blijft.
- **Bijnamen:** heeft een contact een bijnaam gepubliceerd, dan staat die boven het gesprek en in de lijst (met het TC-id erachter). De app vraagt de bijnamen bij het starten en daarna elke 6 uur opnieuw op bij de relay.
- **Niet meer actieve gebruikers:** de relay vergeet een gebruiker die hij 30 dagen niet heeft gezien. Zo'n gesprek staat grijs in de lijst met "(niet actief)"; typen en versturen kan dan niet meer, alleen verwijderen (lang indrukken). Komt de gebruiker terug, dan wordt het gesprek weer gewoon. Een Toon die zelf lang uit stond, meldt zich bij de relay vanzelf opnieuw aan, met hetzelfde id.
- **Forward secrecy per bericht:** Ieder bericht gebruikt een nieuw efemeer X25519-sleutelpaar + **XChaCha20-Poly1305** + Ed25519-handtekening. De VM-relay ziet alleen onleesbare ciphertext.
- **Geen verplichte persoonsgegevens:** Automatische registratie op basis van publieke sleutel (`TC-XXXX-XXXX`). De bijnaamgids is **opt-in** (standaard uit).
- **Blokkeren & "Alleen contacten":** Geblokkeerde gebruikers worden zowel lokaal als op de relay geweigerd.

## VM-relay starten (op `158.178.156.110`)
```sh
cd server
docker compose up -d --build
```
Poort `8765` (HTTP, payload is al E2EE) of met optionele TLS via `Caddyfile` op poort `8443` (`https://158.178.156.110:8443`).
