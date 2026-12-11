# Crypto Tracker

Marketplace integration for FreeToon that tracks cryptocurrency prices via CoinGecko's free public API.

## Features
- **Tile**: Live price and 24h change for the configured primary coin.
- **Detail Screen**: Interactive price history chart across multiple timeframes (24h, 7d, 30d, 1y, max).
- **Multi-coin**: Configurable via `/mnt/data/integrations/crypto/crypto.conf`.


## Changes
- 1.0.1: the tile gets its price and 24h change: the daemon posts them to FreeToon (`/api/v1/marketplace/apps/crypto/state`, port 10081) every 2 minutes, as the other apps do. It used to rely on BoxTalk, which nothing fed, so the tile stayed empty. Prices of very small coins (exponent notation from CoinGecko) are read whole.
