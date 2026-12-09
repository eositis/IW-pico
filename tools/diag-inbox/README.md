# Diagnostic inbox

A small HTTPS receiver for the report the Apple II card sends when you press `S` on a diagnostic page. It files each JSON body and does nothing else. It does not apply settings, and it is not a driver portal.

The card always posts to `https://iwprint.ositis.lv/report`. Point that name at the machine running this program, on port 443. The firmware encrypts the connection the same way it talks to a printer: the server certificate is not checked. Use a real certificate on the public host anyway, so a browser pointed at the name is not wide open.

## Token

`token` in this directory is the bearer string. The firmware build embeds the same file. Change it, rebuild the UF2, and restart the inbox together. It only reduces stray posts. Anyone with the firmware image can read it.

## Run

Python 3, standard library only. From this directory, on macOS or Linux:

```
python3 inbox.py --bind 0.0.0.0 --port 443 \
    --cert /path/fullchain.pem --key /path/privkey.pem
```

`--bind` is the listen address. `--cert` and `--key` are PEM files. Reports land in `inbox/<utc-date>/<id>.json`. `inbox/index.txt` gains one line per report: time, email, build, printer model.

A `POST /report` must send `Authorization: Bearer <token>`, `Content-Type: application/json`, and a body whose `schema` is 1 and whose `email` is a non-empty string. The reply is `{"schema":1,"id":"<id>"}`. Anything else is a short JSON error and is not stored.

The card's Wi-Fi passphrase is not in the body. Do not add a path that writes those files back to a card.
