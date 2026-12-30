#!/bin/sh
# Called by FreeToon's integrations-install.sh when the app is removed (from
# FreeToon 1.0.53): takes the Matter bridge itself (about 400 MB) off the Toon
# too. The pairing stays, unless --purge is given.
exec /bin/sh "$(dirname "$0")/bridge/matter-setup.sh" remove "$@"
