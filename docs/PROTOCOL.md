# KeyNest serial protocol (0.4)

One UTF-8 JSON object per newline over USB CDC. Every request includes `id` and `cmd`; replies repeat `id` and include `ok`.

| cmd | request fields | successful response | locked |
|---|---|---|---|
| hello | — | device, fw, locked; count and max only if unlocked | yes |
| settime | epoch (Unix seconds) | — | yes |
| list | — | items=[{i,name,user,email,url,notes}] | no |
| add | name,user,email,url,notes,pass | — | no |
| update | i,name,user,email,url,notes,pass (omitted = keep; empty = clear) | — | no |
| delete | i | — | no |
| reveal | i (required) | items=[{i,pass}] for exactly one account | no |
| export | — | items=[{i,pass}] for all accounts | no |
| health | — | items=[{i,weak,reused,duplicate,missing}] | no |

Reveal and export each require separate physical approval. The screen identifies one account or ALL passwords; a select hold allows, a tap/long hold/20-second timeout denies. The simulator uses terminal `allow` or `deny` only while a request is pending. `reveal` without an index never exports. The desktop client allows 25 seconds for approval and 30 seconds for ordinary commands.

Health runs on the device: weak = fewer than 12 bytes; missing = empty; reused = same nonempty password in another account; duplicate = same case-insensitive name and exact username/email. These are heuristics, not a breach database or strength guarantee.

Errors: `locked`, `bad_args`, `bad_index`, `full`, `storage`, `unknown_cmd`, `denied`.
Limits in UTF-8 bytes: name 31, username 127, email 63, password 127, URL 127, notes 255. Indexes are storage positions, not display order. This document describes serial protocol revision 0.4, implemented by KeyNest firmware v1.0.0 and its matching desktop client. The export response carries plaintext secrets over the USB serial connection to the desktop app; the app then places them directly into the password-protected AES-256 ZIP archive without creating a separate plaintext export file.
