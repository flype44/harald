# dist/icons: Workbench icons

Source art and generator for the `.info` icons Harald installs. The produced `.info` files are
committed as static binary assets under `dist/`, so building Harald needs no Python, pypng or
icontool: the files here only matter when an icon is made again. The same pipeline as in
Neptune and lwip-amiga.

| Output (committed) | From | Kind |
|---|---|---|
| `dist/Harald.info` | `Harald.png` + `Harald.info.src` | tool (stack 32768, no tooltypes), ColorIcon + classic fallback; installed beside `Prefs/Harald` |
| `dist/HaraldAudioCX.info` | `Harald.png` + `HaraldAudioCX.info.src` | tool (stack 32768; tooltypes `DONOTWAIT`, `CX_PRIORITY`, `CX_POPKEY`, `CX_POPUP`, `DEVICE` and `PLAYER` disabled in parentheses, and an `APP` for each player known), installed beside `Tools/HaraldAudioCX`. The committed file was made on an Amiga from `Harald.info` with these tooltypes, not yet by this pipeline |

`Harald.png` is drawn by `draw_harald.py`: a blue key cap with a white H. It is original art
for this project (MPL-2.0) and deliberately not the Bluetooth logo, which Harald does not use.

`make_icons.py` drives the icontool fork, one invocation per icon. Descriptor keys are `TYPE`,
`STACK`, `DEFAULTTOOL`, `TOOLTYPES` (boolean) and a repeatable `TOOLTYPE = KEY=VALUE`.

## Making them again

Host-side only. Needs python3 with pypng (a venv is fine) and the
[icontool fork](https://github.com/rondoval/icontool), branch `set-defaulttool`:

```sh
python3 -m venv .venv && .venv/bin/pip install pypng
.venv/bin/python draw_harald.py
ICONTOOL=/path/to/icontool/icontool .venv/bin/python make_icons.py
```
