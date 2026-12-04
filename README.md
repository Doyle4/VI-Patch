<h1 align="center">VI-Patch</h1>

<p align="center">
  <strong>Patches for Grand Theft Auto VI PS5.</strong><br>
</p>

<p align="center">
  <code>PPSA38500</code> &nbsp;&middot;&nbsp;
  <code>v01.002.001</code> &nbsp;&middot;&nbsp;
  <code>v01.002.002</code>
</p>

---

VI-Patch is a set of patches for Grand Theft Auto VI. Use them with [PS Patch System](https://github.com/illusionyy/ps-patch-system), or with the **VI-Patch Payload**.

---

## Patches

- **Unlock FPS (XML only)**: 60 FPS at 60 Hz, or 120 FPS at 120 Hz (forced on in PS Patch System settings).

- **60 FPS**: removes the 30 fps cap. Needs 120 Hz forced on in PS Patch System settings.

- **40 FPS**: locks the game at a steady 40 FPS. Needs 120 Hz output (forced on in PS Patch System settings).

- **1080p**: renders the game at 1080p instead of 1440p. Works on its own (30 FPS) or together with 60 FPS.

- **720p**: renders at 720p instead of 1440p, Use it together with 60 FPS.

- **PS5 Pro (TAA / PSSR) preset**: The game uses the base PS5 graphics preset, for more FPS. **with TAA** gives the most FPS; **with PSSR** keeps the Pro's PSSR upscaler Use only one. Made By [Criminal](https://github.com/TheaCriminal) and Raul.

- **Ultrawide 21:9 / 32:9**: for ultrawide monitors. The game renders 21:9 or 32:9 squeezed into the 16:9 signal (the PS5 only outputs 16:9), and your monitor stretches it back. Not compatible with Third person FOV patch.

- **Weather fix**: on version 01.002.001 the weather gets stuck on sunny days (a game bug). This brings back rain, storms, hurricanes, fog and the four seasons.

- **Weather fix Classic**: the first Weather fix. Rain, storms, fog and all seasons come back, without following the story chapters. Use this **or** Weather fix, not both.

- **Uncensored Experimental Patch**: Australia/New Zealand version Restores the removed items and their stamina boost.

- **Close game fix**: fixes the hang and the `CE-108255-1` error when you close the game. Made by [Eizovoid](https://github.com/Eizovoid/gta-vi-ps5-patches).

- **First person**: press **R3** + **D-pad Right** to switch between first and third person. FOV can be change using the Unlock hidden settings patch.

- **Skip intro logos**: the Rockstar logo movie is skipped, so the game goes straight to loading.

- **Mandy replaces Lucia**: Lucia becomes Mandy, with her own face, body and outfits. Works in a new game and on loaded saves: on a save, Lucia's saved look turns into Mandy a few seconds after loading.

- **Vicky replaces Lucia**: Lucia becomes Vicky, with her own face and default outfit. Just a model swap, expect bugs. Works in a new game and on loaded saves: on a save, Lucia's saved look turns into Vicky a few seconds after loading.

- **Custom radio (payload only)**: a new **Custom** station in the radio wheel that plays **your own music**. Put **MP3, FLAC, OGG or WAV** files in `/data/vi-patch/radio/` or create a folder called `radio` on a USB drive and use it. In a car, open radio menu and pick **Custom** its has [VI icon](https://github.com/ZiZc3/VI-Patch/blob/main/src/icon/custom-icon-flat.png). **L3** + **D-pad Right / Left** = next / previous song. New songs are found every time the game starts.

- **Custom radio (payload only)**: a new **Custom** station in the radio wheel that plays **your own music**. Put **MP3, FLAC, OGG or WAV** files in `/data/vi-patch/radio/` or in a folder called `radio` on a USB drive. In a car, open the radio wheel and pick **Custom** (the [VI icon](https://github.com/ZiZc3/VI-Patch/blob/main/src/icon/custom-icon-flat.png)).
  - **Folders:** make folders inside `radio`, one per playlist (up to 16). Each one shows its own name and picture in the wheel (put a `cover.png` or `cover.jpg` in the folder).
  - **Controls:** **R2 / L2** (wheel open) = next / previous song · **L3** (wheel open) = next folder · **L3 + D-pad Right / Left** = next / previous song anytime.

- **Unlock hidden settings (payload only)**: shows the settings game hide in the menu. **Camera → First Person** field of view and in vehicles, head bob, camera auto level, first person in cover / vehicles / ragdoll, hood camera, underwater and **Controller → First Person Aim and Look** first-person look and aim sensitivity and acceleration, plus mouse settings.

- **Third person FOV (payload only)**: a wider or closer third-person view, set in `/data/vi-patch/fov.txt` and can be changed while you play.

- **No clothing**: hold **D-pad Down** and press **R3** to take the clothes off. Do it again to put them back on. Works on Jason and Lucia.

- **Freecam**: press **R3** + **D-pad Left** to fly the camera freely, and again to go back. **Left stick** moves, **right stick** looks, **R1** / **L1** go up / down, hold **R2** to go faster or **L2** to go slower, **D-pad Up** / **Down** double or halve the speed (with the payload it is kept in `/data/vi-patch/freecam.txt`). The game keeps running and the character stays where it is. Made by [SoftCastleCode](https://github.com/SoftCastleCode).

- **Gyro aim**: aim by moving your controller. Hold **L2** in third person, first person and when aiming down sights (**R3** while aiming in first person). In the payload it is the **Gyro Aim** row in the **VI-PATCH** tab (off by default). The **Camera** tab has separate **Gyro Sensitivity X** and **Gyro Sensitivity Y** sliders for the left/right and up/down sensitivity.

- **No Vignette**: no dark corners when you drive fast or aim.

- **No Dark Edges**: removes the darkening at the top, bottom and sides of the screen.

- **No Motion Blur**: fully removes the motion blur, The game's own setting only lowers it.

- **No Bloom**: removes the bloom glow around lights, the sun and the sky.

- **No depth of field**: turns off the depth of field effect.

- **No lens flare**: removes lens flares from the sun and lights.

- **No Camera Shake**: removes the camera shake when shooting, from explosions and while driving fast.

- **Color filter (payload only)**: give the whole game a color look from the VI-PATCH tab → Picture. Color Filter picks the look Changes live and is kept for the next start; the game's own effects (and cutscenes that use them) take over while they run. **Needs Unlock hidden settings**. Made by [SoftCastleCode](https://github.com/SoftCastleCode).

  <table>
  <tr><td align="center"><a href="images/color-filter/off.jpg"><img src="images/color-filter/off.jpg" width="260" alt="0 Off (the game)"></a><br>0 Off (the game)</td><td align="center"><a href="images/color-filter/vice-neon.jpg"><img src="images/color-filter/vice-neon.jpg" width="260" alt="1 Vice Neon"></a><br>1 Vice Neon</td><td align="center"><a href="images/color-filter/miami-pink.jpg"><img src="images/color-filter/miami-pink.jpg" width="260" alt="2 Miami Pink"></a><br>2 Miami Pink</td></tr>
  <tr><td align="center"><a href="images/color-filter/mexico-filter.jpg"><img src="images/color-filter/mexico-filter.jpg" width="260" alt="3 Mexico Filter"></a><br>3 Mexico Filter</td><td align="center"><a href="images/color-filter/golden-hour.jpg"><img src="images/color-filter/golden-hour.jpg" width="260" alt="4 Golden Hour"></a><br>4 Golden Hour</td><td align="center"><a href="images/color-filter/synthwave.jpg"><img src="images/color-filter/synthwave.jpg" width="260" alt="5 Synthwave"></a><br>5 Synthwave</td></tr>
  <tr><td align="center"><a href="images/color-filter/noir.jpg"><img src="images/color-filter/noir.jpg" width="260" alt="6 Noir"></a><br>6 Noir</td><td align="center"><a href="images/color-filter/old-film.jpg"><img src="images/color-filter/old-film.jpg" width="260" alt="7 Old Film"></a><br>7 Old Film</td><td align="center"><a href="images/color-filter/night-vision.jpg"><img src="images/color-filter/night-vision.jpg" width="260" alt="8 Night Vision"></a><br>8 Night Vision</td></tr>
  <tr><td align="center"><a href="images/color-filter/bleach.jpg"><img src="images/color-filter/bleach.jpg" width="260" alt="9 Bleach"></a><br>9 Bleach</td><td align="center"><a href="images/color-filter/cold-blue.jpg"><img src="images/color-filter/cold-blue.jpg" width="260" alt="10 Cold Blue"></a><br>10 Cold Blue</td><td align="center"><a href="images/color-filter/matrix.jpg"><img src="images/color-filter/matrix.jpg" width="260" alt="11 Matrix"></a><br>11 Matrix</td></tr>
  </table>

---

## XML or Payload?

Most patches work with **both**. A few don't:

- 📦 **Payload only:** Custom radio · Unlock hidden settings · Third person FOV · Color filter · 120 Hz switch
- 📄 **XML only:** Unlock FPS

> [!NOTE]
> Patches marked **(payload only)** or **(XML only)** in the list below only work with that one.

---

Use either the XML or the payload, not both.

## Run XML

You need a PS5 with **[PS Patch System](https://github.com/illusionyy/ps-patch-system)** running.

1. Copy `PPSA38500.xml` to `/data/user/patches/xml_prospero/`.
2. Turn on the patches you want in PS Patch System.
3. Start the game.

## Run Payload

1. Send `vi-patch.elf` with your payload loader **before** you start the game.
2. Start the game.
3. 60 FPS and Weather fix on by default. and you can enable other patches in `/data/vi-patch/vipatch.txt`

> [!TIP]
> **Choose your patches** in `/data/vi-patch/vipatch.txt` (made on the first run). Set a patch to `1` for on or `0` for off, then send the payload again before you start the game.
>
> ```ini
> 60 FPS=1
> 40 FPS=0
> 120 Hz=1
> 1080p=0
> 720p=0
> First person=0
> No Vignette=0
> No Dark Edges=0
> No depth of field=0
> No lens flare=0
> No Motion Blur=0
> No Camera Shake=0
> No Bloom=0
> Freecam=0
> Gyro aim=0
> Custom radio=1
> Skip intro logos=0
> Weather fix=1
> Weather fix Classic=0
> No clothing=0
> Mandy replaces Lucia=0
> Vicky replaces Lucia=0
> Close game fix=0
> Uncensored=0
> PS5 preset on PS5 Pro with PSSR=0
> PS5 preset on PS5 Pro with TAA=0
> Unlock hidden settings=1
> Ultrawide 21:9=0
> Ultrawide 32:9=0
> FOV=1
> ```

### Payload Manager

Install and update the payload from **[PS5 Payload Manager](https://github.com/itsPLK/ps5-payload-manager)**:

1. Go to **Settings** → **Manage Sources** → **Add Source**.
2. Paste this URL and press **Add**:
   ```
   https://github.com/ZiZc3/VI-Patch/releases/latest/download/payloads.json
   ```
3. Install **VI-Patch** from the **Get Payloads** category. New versions show up as updates.

> [!IMPORTANT]
> The patches are made for game version **01.002.001** and **01.002.002** only.

---

## Credits

- **[PS Patch System](https://github.com/illusionyy/ps-patch-system)** by illusionyy: the patch loader
- **[Eizovoid](https://github.com/Eizovoid/gta-vi-ps5-patches)**: the Close game fix
- **[idarius](https://github.com/idarius)** & **[TaPiOn-](https://github.com/TaPiOn-)**: findings behind the Weather fix
- **Criminal**: the 60 FPS patch, Unlock FPS, the frame-time fix and the PS5 Pro presets
- **[HSgod](https://github.com/HSgod/ps5-fpsunlocker-gta6)**: research on the 30 FPS cap and the render resolution, and the 120 Hz route
- **[OverkillLabs3](https://github.com/OverkillLabs3)**: the research and patch behind No Dark Edges
- **[Kemerd / Broadside-RT](https://github.com/Kemerd/Broadside-RT)**: the projection method used by the FOV patch
- **[SoftCastleCode](https://github.com/SoftCastleCode)**: the Freecam, the no clothing fix and the Color filter, Mandy / Vicky on loaded saves
- **[Swordpdf](https://github.com/Swordpdf/ps5-mvfg)**: the 120 Hz timing used by the payload
- **[mackron / dr_libs](https://github.com/mackron/dr_libs)** and **Sean Barrett / stb_vorbis**: the MP3, FLAC, WAV and OGG decoders of Custom radio (public domain)
- **[Gyro4All](https://github.com/gfgerard/Gyro4All)** by gfgerard: the camera method behind Gyro aim (MIT)
- **[lowbit](https://github.com/lowbit)**: the work behind the song name in the wheel, R2 / L2 skip, live broadcast and loudness levelling of Custom radio
