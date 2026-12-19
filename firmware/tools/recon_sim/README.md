# recon_sim — PC render harness for the Recon UI

Compiles the **actual** `recon_ui.c` (+ `recon_icons.c`, `recon_font_bold.c`) the
deck runs, against LVGL v9.5 on a PC, and dumps an 800x480 RGB565 framebuffer so a
Recon layout can be verified visually *before* flashing the deck.

```
git clone --depth 1 -b release/v9.5 https://github.com/lvgl/lvgl
./build.sh
./recon_sim 3 1 drone.rgb565     # view 3 = Drone, 1 canned contact
```
Convert the raw frame to PNG (RGB565 LE, 800x480), e.g. with PIL.

`recon_client_stub.c` serves canned data; `main.c` drives one view via the
`RECON_UI_SIM`-only hook `recon_ui__sim_select()`. Nothing here ships to the deck.
