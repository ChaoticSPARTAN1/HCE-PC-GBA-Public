# Character sprite sheet contract

The cooker (`tools/cook_art.py`) loads player/bot sprites per weapon from
`assets-local/baked/sprites/soldier_<weapon>.png` (falling back to `art/`).
Any sheet that meets this contract drops in without code changes; rebuild with
`make` and the ROM picks it up.

| Item | Value |
|---|---|
| Weapons | `pistol`, `assault_rifle`, `sniper_rifle`, `rocket_launcher`, `needler`, `plasma_rifle` (later: `shotgun`, `plasma_pistol`, `fuel_rod`, `flamethrower`) |
| Sheet size | 256x336 RGBA PNG: 8 columns x 7 rows of 32x48 cells |
| Columns | Facing 0..7, 45° apart; column 0 faces the camera; clockwise seen from above |
| Rows | 0 idle, 1–4 walk cycle, 5 firing (muzzle flash included), 6 dead |
| Alpha | 0 or 255 only |
| Colours | ≤ 48 opaque colours per sheet |
| Armour colour keys | Paint recolourable armour in exactly `#FF00FF` (light), `#C000C0` (mid), `#800080` (dark); the game swaps them for the player's chosen colour |
| Feet | Bottom edge of the cell is the ground contact point, horizontally centred |

The profile-screen preview uses row 0 of the `assault_rifle` sheet at 2x.
Retail-derived sheets must stay under `assets-local/` (ignored); never commit or
publish them.
