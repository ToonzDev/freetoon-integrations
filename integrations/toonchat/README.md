# ToonChat (FreeToon E2EE Messenger)

End-to-end versleutelde tekstberichten tussen Toons via een lichte VM-relay (`158.178.156.110`).

## Beveiliging & Privacy-by-Design
- **E2EE-cryptografie (Monocypher):** Elke Toon genereert lokaal een **Ed25519** (signeren) en **X25519** (sleuteluitwisseling) sleutelpaar (`/mnt/data/integrations/toonchat/identity.key`, mode `0600`).
- **Forward secrecy per bericht:** Ieder bericht gebruikt een nieuw efemeer X25519-sleutelpaar + **XChaCha20-Poly1305** + Ed25519-handtekening. De VM-relay ziet alleen onleesbare ciphertext.
- **Geen verplichte persoonsgegevens:** Automatische registratie op basis van publieke sleutel (`TC-XXXX-XXXX`). De bijnaamgids is **opt-in** (standaard uit).
- **Blokkeren & "Alleen contacten":** Geblokkeerde gebruikers worden zowel lokaal als op de relay geweigerd.

## VM-relay starten (op `158.178.156.110`)
```sh
cd server
docker compose up -d --build
```
Poort `8765` (HTTP, payload is al E2EE) of met optionele TLS via `Caddyfile` op poort `8443` (`https://158.178.156.110:8443`).
