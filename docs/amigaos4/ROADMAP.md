# After the beta

## Hotbar: macros and targeting

The EC-style hotbar already takes spells, skills, items, abilities, built-in
actions (bandage self, last spell, attack last…) and assistant macros. The
classic Options → Macros entries can't go on it yet: they have no names,
only a key and a list of actions.

1. **Classic macros on the bar, labelled by what they do**, for example
   "Alt+1: Cast Greater Heal, Target Self". Assigning one runs that macro.
2. **Cast-and-target spell slots**, the way Razor does it: "target self" or
   "target last" answers the target cursor that follows the cast, so Greater
   Heal self or Cure self is one click. This builds on the hotbar's existing
   pending-cast queue (disarm before casting).
3. **Party and friends**: "most injured party member" from the party health
   bars, and a small per-character friends list to target from.

Items 1 and 2 use only the normal gump UI, so they work on every platform,
AmigaOS included.

## A1222 (SPE) build

Build libgcc's soft-float routines with the SPE build's flags, so float
maths is correct. Then measure it against the classic build, put it in the
package, and let the Installer offer it on the A1222.

## Rendering

- Night and light levels (the skipped multiply pass)
- The black rectangle under the game view
- Text sprites are recreated every frame
