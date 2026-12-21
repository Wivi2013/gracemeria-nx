<h1 align=center>Ace Combat 6: Fires of Liberation - Native NX Port</h1>

Native port of the 2007's installment on the Ace Combat series: **Ace Combat 6: Fires of Liberation from Xbox 360**.

There is no emulation here. None, zilch, nada. It is pure PowerPC code translated to C++ using [ReXGlue](https://github.com/rexglue/rexglue-sdk), and recompiled by me. This port runs on Deko3D with shaders 
recompiled to run specifically on the Switch. This port has DLC support and runs on any Switch console without any kind of overclocking.

> [!NOTE]
> You need your own Xbox 360 copy of the game. I don't want the ninjas of Bandai Namco to raid my house.

## How to install

> [!NOTE]
> The only version supported is the Ace Combat 6 USA disc in .iso format.

1: Open the [installer page]() made specifically for this port.

2: Drop your legal dump of Ace Combat 6 on the page, or click the box to pick it.

  2.1: The page shows your disc's media ID. Attach the Title Update 2 package for that media ID (`TU_12K2212_000001C000000.00000000000GB` for the USA disc, found in `Content/0000000000000000/45410822/000B0000/` on your Xbox 360).

  2.2: Optional: attach your DLC packages too, and the installer copies them to the `DLC` folder.

  2.3: Optional: add a nice icon for your game from SteamGridDB to make it look nice on your home page.

3: Press `Save as ZIP` then let the the browser do its thing. It will then download the recompiled game with everything you need for the port to run on your Switch.
  
  3.1: You can alternatively plug your console's SD card or console itself (in Hekate UMS mode), select `Write to SD card` and then select your SD card's root folder. You can skip next step if you done that.

4: Extract the contents of the .zip and move them to the root of your Switch's SD card.

5: Create a forwarder for the game with Sphaira. Set address space to 39 Bit and 4 CPU cores.

6: Play the game (optional).

The game folder should look like this at the end

```text
/switch/gracemeria-nx/
      DLC/                          (your DLC packages)
      game_root/                    (the game itself)
          Movies/                   (in-game cutscenes)
          NFS/                      (Game assets)
          default.xex               (360 executable)
      shaders/
          nfsps_shaders.nfsp        (pre-decompiled shading data)
      tu/                           (your Title Update 2, extracted by the installer)
          default.xexp
          50BOOST.BIN
          NAMES.HOO
          ZDIR.BIN
      nfsps.nro                     (the executable)
      nfsps.toml                    (game settings/debug options)
```

# In-game Quick Settings menu

This port comes with a built-in quick settings menu that allows the customization of some gameplay features and accessibility settings.

### How to access:
Press L and + at the same time to open the menu. It will open the following menu:

<div align="center">

</div>

These settings are changed at the time you apply and get saved on the configuration file. So every time you open the game, it will be configured just as it was last time you played.

# DLC Support

This port has support for all DLCs that are available for the 360 version of the game. You need to put your legally owned and dumped files inside `sdmc/switch/gracemeria-nx/dlc`
The game automatically detects the DLCs installed in that folder apply for them to be used in the next time you boot the game.

Here you will learn what all DLCs that are available and their file name, which is handy to identify them:
```text

```
## Performance

This port is design around stock Dev OC, which is `1244/460/1331`. You don't need to change any settings in sys-clk or Horizon OC since it already asks for those frequencies when it boots up.

### Expected framerate and performance in each part of the game

<div align="center">

`These numbers where taken while using the console at 1224/460/1331`

| Scenario | Framerate |
| --- | --- |
|  |  |
|  |  |
| Movie cut-scenes | 30 FPS |
| Rendered cut-scenes| 30 FPS |
| Menus | 60 FPS |
| Race day menu | 28~30 FPS |
| Garage | 30 FPS |
 
</div>
60 FPS is achievable with overclock! Read the next section to learn more about it

## Overclocking

You WILL need to overclock your console to be able to play the game in 60 FPS. The following content will help you get that configured.
Why overclocking is needed? It is because at 60 FPS, it is pushing double the frames the 360 originally made.

> [!CAUTION]
> Overclocking is inherently risky so tread carefully. V1 consoles are usually very limited by nature of being older units.
> V2/Lite and OLED consoles can be pushed further because of the updated SOC they have (Tegra X1+).
> Make sure to follow the guides below. I am not responsible by any damage your console may suffer by improper settings.

These guides explain how to do it:

- **[How to get 60 FPS](https://rentry.org/howtoget60fps)**
- **[Mariko guide](https://rentry.co/mariko)**
- **[Erista guide](https://rentry.co/erista)**
- **[How to test stability](https://rentry.co/howtoteststability)**

*Special thanks for the Horizon OC team and discord server*

### Recommended clock Profiles

<div align="center">

| Mode | CPU | GPU | Memory |
| --- | --- | --- | --- |
| Handheld - Baseline | 1224.0 MHz | 460.8 MHz | 1331 MHz |
| Handheld - 30 constant | 1581 MHz | 460 MHz | 1331 MHz |
| Docked - 30 Stock | 1785 MHz | 768 MHz | 1600 MHz |
| Docked* 60 (Erista Max) | 2091 MHz | 921 MHz | 1866 MHz |
| Docked* 60 (Mariko Only) | 2397 MHz | 1152 MHz | 2133 MHz  

<div align="left">

*While you are plugged into an OEM (Original Nintendo) charger, docked recommended clocks apply to it as well.

`Erista = V1. Mariko = V2/Lite/OLED`

Make sure to read the guides to learn about the limits of your hardware!
DO NOT reuse configurations from other people, specially if they undervolted their console. That skews power consumption, which means
that their limits might be too much for your console. The limits I listed in this repository are based on stock operations on consoles
that had no undervolt to speak of, which means they are the worst case scenario you can get. With undervolt, expect better results and
able to reach higher frequencies without hitting the limits.

# Building yourself

WIP

## Credits:

[Holy](https://github.com/HolyJoey) for the amazing stylized website and whole extra pizazz with the custom quick-settings menus.

[marc.andre](https://www.tiktok.com/@rakuwoo) for testing my ports and showing them to the world with his TikTok profile.

The entire [Horizon OC dev team and discord server](https://github.com/Horizon-OC/Horizon-OC) for helping me through the whole process.

[ChanseyIsTheBest](https://github.com/ChanseyIsTheBest) for technical documentation with "Ultimate-Base".

## Legal

No affiliation with Bandai Namco or Nintendo. "Ace Combat" and "Ace Combat 6: Fires of Liberation" are trademarks of Bandai Namco.
This repository contains no assets or program code from the original game. Users must provide their own legally obtained copy. 
Running homebrew requires custom firmware, which is against Nintendo's TOS. Doing so risks a ban on your console. You have been warned.
