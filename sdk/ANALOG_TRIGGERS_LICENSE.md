# Analog trigger code: license and required credit

Copyright (C) 2026 Wivi2013
https://github.com/Wivi2013/prostreet-nx

## What this covers

"The analog trigger code" means these parts of ProStreet NX:

- `include/rex/input/switch/analog_trigger.h`, the whole file.
- The analog trigger additions in `src/input/switch/switch_input_driver.cpp` and `include/rex/input/switch/switch_input_driver.h`: the `input_analog_triggers` setting, the CTB start-up and shutdown, and the code that reads the triggers and passes them to the game.

It does not cover the rest of those two driver files or the Controller ToolBox client library in `thirdparty/ctb-client`. They belong to their own authors and keep their own licenses.

## License

The analog trigger code is licensed under the GNU General Public License, version 3, with the additional terms below. They are added under sections 7(b) and 7(c) of that license. The full license text is in the `LICENSE` file at the root of the ProStreet NX repository.

## Additional terms

If you convey the analog trigger code, or a work based on it, in source or binary form:

1. **Keep the notices.** Keep the copyright notice, the author name and the reference to these terms in every source file that contains the code. Include this file with the source.
2. **Keep the credit.** Preserve this attribution in this file, and in the Appropriate Legal Notices (such as an about, credits or license screen) of any work that displays them:

   > Analog trigger support by Wivi2013, from ProStreet NX (https://github.com/Wivi2013/prostreet-nx)

3. **Do not misrepresent the origin.** Do not present the code as your own work or as someone else's. Mark modified versions as changed from the original.

If you do not follow these terms, section 8 of the GNU General Public License applies, and your permission to use the code can end.

Please also put the attribution in the README and release notes of your project.
