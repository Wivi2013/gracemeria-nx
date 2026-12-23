<h1 align=center>Ace Combat 6: Fires of Liberation - Native NX Port</h1>

Native port of the 2007 installment of the Ace Combat series: **Ace Combat 6: Fires of Liberation from Xbox 360**.

There is no emulation here. None, zilch, nada. It is pure PowerPC code translated to C++ using [ReXGlue](https://github.com/rexglue/rexglue-sdk), and recompiled by me. This port runs on Deko3D with shaders 
recompiled to run specifically on the Switch. This port has DLC support and runs on any Switch console without any kind of overclocking.

> [!NOTE]
> You need your own Xbox 360 copy of the game. I don't want the ninjas of Bandai Namco to raid my house.

## How to install

> [!NOTE]
> The supported versions are the Ace Combat 6 USA and European discs, in .iso format.

1: Open the [installer page](https://wivi2013.github.io/gracemeria-nx/) made specifically for this port, in Chrome or Edge on a computer.

2: Drop your legal dump of Ace Combat 6 on the page, or click the box to pick it.

  2.1: The page shows your disc's media ID. Attach the Title Update 2 package for that media ID (`TU_174Q1UH_0000010000000.00000000000G8` for the USA disc, `TU_174Q1UH_0000014000000.00000000000G9` for the European one, found in `Content/0000000000000000/4E4D07D1/000B0000/` on your Xbox 360).

  2.2: Optional: attach your DLC packages too, and the installer copies them to the `dlc` folder.

  2.3: Optional: add a nice icon for your game from [SteamGridDB](https://www.steamgriddb.com/search/icons?term=ace+combat+6) to make it look nice on your home page.

3: Press `Start building` then let the browser do its thing. It builds the port from your own files, right there on your computer: nothing gets uploaded. It takes about 8 minutes on a fast computer (32 GB of RAM recommended, it uses around 10 GB). Keep the tab open.

  3.1: When it is done, press `Save as zip`.

  3.2: You can alternatively plug your console's SD card or console itself (in Hekate UMS mode), select `Write to SD card` and then select your SD card's root folder. You can skip next step if you done that.

4: Extract the contents of the .zip and move them to the root of your Switch's SD card.

5: Create a forwarder for the game with Sphaira. Set address space to 39 Bit and 4 CPU cores.

6: Play the game (optional).

The game folder should look like this at the end

```text
/switch/gracemeria-nx/
      dlc/                          (your DLC packages)
      game_root/                    (the game itself)
      shaders/                      (the game's shaders, translated for the Switch)
      update/                       (your Title Update 2, extracted by the installer)
          default.xexp
      ac6.nro                       (the executable)
      ac6.toml                      (game settings/debug options)
```

# In-game Quick Settings menu

This port comes with a built-in quick settings menu that allows the customization of some gameplay features and accessibility settings.

### How to access:
Press L and + at the same time to open the menu. It has the following pages:

| Page | Settings |
| --- | --- |
| General | Language, game region, frame rate cap, rumble and its intensity, Xbox button layout |
| Graphics | Resolution, dynamic resolution, brightness, anti-aliasing |
| Menu | Menu style, background opacity, the buttons that open it, FPS counter |
| Achievements | The ones you unlocked |

These settings are changed at the time you apply and get saved on the configuration file. So every time you open the game, it will be configured just as it was last time you played.

# Languages

The game plays in English, German, French, Italian, Spanish or Japanese. All of the text comes from your own disc.

| Language | Text and subtitles | Voices |
| --- | --- | --- |
| English, German, French, Italian, Spanish | Set `Language` in the quick settings menu. `System` follows your console's language. | English |
| Japanese (USA disc) | Set `Game region` to `Japan` and `Language` to `日本語`. | Japanese or English, chosen in the game's own options |

Restart the game after changing either of them. A language the disc doesn't have is shown in English, and some words drawn into pictures stay in English. The European disc has corrected texts, and translates the cockpit's words too.

# Analog triggers (optional)

The Switch only sees ZL and ZR as on/off buttons. With [Controller ToolBox (CTB)](https://github.com/zktvml/Controller-ToolBox-CTB) installed, the port reads the real L2/R2 travel, so you can press the throttle and brake halfway.

- You need a controller with analog triggers, such as a DualSense, DualShock 4 or Xbox controller.
- Dead zone, range and curve are set in CTB.
- CTB is not included, and it replaces Mission Control and sys-con with its own versions. Read its install notes and back up your SD card first.
- To turn this off, add `input_analog_triggers = false` to `ac6.toml`.

Without CTB, ZL and ZR work as on/off buttons.

# DLC Support

This port has support for all DLCs that are available for the 360 version of the game. The installer page can copy them for you, or you can put your legally owned and dumped files inside `sdmc:/switch/gracemeria-nx/dlc` yourself.
The game automatically detects the DLCs installed in that folder and installs them the next time you boot it.

These are the packages the port was tested with and their file names, which is handy to identify them:
```text
F8AD95FDA9CD0DCEF11A3AD25297B062EA24640D4E   ACE OF ACES MISSION 01
C425335B83D11E0C696F888F363AF6D9BAAD47BA4E   ACE OF ACES MISSION 02
153577472987769B59AE7CF4791DB44F31D04C5C4E   ACE OF ACES MISSION 03
86512B783AC78A6D058A52182A4B3FA0FE5D5F734E   ACE OF ACES MISSION 04
00632739DB72A0459E8380C4047E4F7C6AFB884F4E   ACE OF ACES MISSION 09
D1264DDFCB6D51347FE5CFDE3D1D8CDDB9544C414E   AIRCRAFT DATA PACK 01
F97357BA8B1EB09E038A7EC327509A12F366789B4E   AIRCRAFT DATA PACK 02
DD74D7C5AD5345499F5582FF7B2E678747E64E674E   AIRCRAFT DATA PACK 03
82861DFF1E252C47EE0781A1318CF887E24CBA874E   AIRCRAFT DATA PACK 04
4BE85338F6CB5C7D5B638B8073259A9F32E096514E   AIRCRAFT DATA PACK 05
030F73D158A33F2329F8EF1249C4DB46507B84A94E   AIRCRAFT DATA PACK 06
272623DE7819948A05E9CB19222169592EF05AFC4E   AIRCRAFT DATA PACK 07
55BF4972362CE3DF871DA17AE3494F62B8CCFEEE4E   AIRCRAFT DATA PACK 08
874E20BCD6B5A2FAFC1EA424F7D28A8D30D44A7B4E   AIRCRAFT DATA PACK 09
4CC38F3EA73C6507E81800BECBE9F8BEA65EC4D24E   AIRCRAFT DATA PACK 10
680652E8FA7C8AB5C5C2164D4201CF0E8BDBB50F4E   BATTLE ROYALE DL 1
55B2800413D66D3473653FC4BA3CD146089C4FC54E   CO-OP BATTLE DL 1
4752DC0D1A72202B87C35F40081ECAEE09240BD74E   CO-OP BATTLE DL 2
63B673C8BF70DA0280EDEE8D879B5A5E23ADEF394E   SIEGE BATTLE DL 1
CC4ECCB6039A43EAC2CFDA91E25459B8107B5C3C4E   TEAM BATTLE DL 1
```
## Performance

This port is designed around stock Dev OC, which is `1224/460/1331`. You don't need to change any settings in sys-clk or Horizon OC since it already asks for the CPU and GPU frequencies when it boots up. It never touches the memory clock.

### Expected framerate and performance in each part of the game

<div align="center">

`These numbers were taken while using the console at 1224/460/1331`

| Scenario | Framerate |
| --- | --- |
| First mission | 30 FPS |
| Movie cut-scenes | 30 FPS |
| Rendered cut-scenes| 30 FPS |
| Menus | 60 FPS |
| Briefing and hangar | 60 FPS |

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

The installer page is the easy way. The whole source is here if you want to work on it: `app/` is the port, `sdk/` the ReXGlue SDK with its Switch layer, `tools/payload/` packs the prebuilt parts of a release, `tools/toolchain/` builds the compiler that runs in your browser, and `installer/` is the page. The build scripts still have my own folders in them. [docs/building.md](docs/building.md) comes from the base and explains the rest.

## Credits:

[Holy](https://github.com/HolyJoey) for the amazing stylized website and whole extra pizazz with the custom quick-settings menus.

[marc.andre](https://www.tiktok.com/@rakuwoo) for testing my ports and showing them to the world with his TikTok profile.

The entire [Horizon OC dev team and discord server](https://github.com/Horizon-OC/Horizon-OC) for helping me through the whole process.

[ChanseyIsTheBest](https://github.com/ChanseyIsTheBest) for [renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base), which this port is built on, and its technical documentation.

[zktvml](https://github.com/zktvml) for Controller ToolBox and its client library, which make analog triggers possible.

[Tom Clay](https://github.com/rexglue/rexglue-sdk) and the [Xenia](https://xenia.jp) team for the ReXGlue SDK, [masterspike52](https://github.com/masterspike52/reNut) for reNut's renderer and [StevensND](https://github.com/StevensND/nfsmw-nx) for the Switch layer.

Everything else this port uses is in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Legal

No affiliation with Bandai Namco or Nintendo. "Ace Combat" and "Ace Combat 6: Fires of Liberation" are trademarks of Bandai Namco.
This repository contains no assets or program code from the original game. Users must provide their own legally obtained copy. 
Running homebrew requires custom firmware, which is against Nintendo's TOS. Doing so risks a ban on your console. You have been warned.

The source code is under the GPL-3.0 ([LICENSE](LICENSE)). The SDK keeps its BSD-3-Clause license, except its analog trigger code ([terms](sdk/ANALOG_TRIGGERS_LICENSE.md)).
