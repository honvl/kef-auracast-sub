# AuracastSub C15 • Flat-panel tray

[Complete C15 print](AuracastSub-C15-020.3mf) · [Tray only](C15-flat-tray-only-020.3mf) · [STEP shells](C15-shell.step)

C15 is [C14](../c14)'s lid, unchanged, on a new tray for subs whose port sits flat in the amp panel: KC92 and Kube MIE (two M3 screws), Kube 8b / 10b / 12b (corner screw). It does not fit the KC62: there is no opening for the raised mount. Not printed yet.

![C15 panel side, section on a flat panel, assembled](C15.png)

## What changed from C14

- The recess for the KC62's raised mount is gone. The tray's back is one flat face.
- Round the plug and both M3 holes the tray is solid from the panel to the board (2.6 mm, 13 layers). The screws clamp lid, board and tray straight onto the panel, with no loose rings.
- It prints in one material with no support.

Heights are C14's. The panel is 4.2 mm below the board's top face, and outside size, joints and lid are the same. A C14 lid fits this tray.

## Pin reach

| Case and sub | Plug body | Pin in the socket |
|---|---|---|
| C14 on the KC62 | 1.5 mm into the mount's pocket, resting on the socket | 6.0 mm |
| C15 (or C14 with rings) on a flat panel, socket flush | ends 0.1 mm above the panel | 5.9 mm |
| The same, socket 1.5 mm down as on the KC62 | ends 0.1 mm above the panel | 4.4 mm |
| KEF KW1, socket 1.5 mm down | none below its base | 5.8 mm (pins 7.3 mm) |

How deep the socket sits on the flat-panel subs is not known. For scale, Samtec gives 3.68 to 6.35 mm of insertion for its ordinary 0.1" socket strip (SSW); KEF's socket type is not known.

The tray is not made thinner to gain reach. The plug's body would then stand proud of the panel and hit a socket that is flush, and the tallest part under the board (U3, 1.75 mm) allows 0.6 mm at most.

## Printing

Open the project at 100% scale with both outer faces down. Bambu Studio P1S, 0.4 mm nozzle, PLA Basic, 0.20 mm layers, three walls, seven top and bottom layers (so the land under the screws is solid), no support. The slice estimates 22 min 23 s and 8.04 g for lid and tray, 14 min 15 s and 3.29 g for the tray alone.

## Mounting

- **KC92, Kube MIE:** both subs come with two cross-head screws sitting in the port's holes (KEF's product photos, heads about 6 mm across). Take those out first. Their length is not known and their heads are not countersunk, so the case gets its own two M3 x 12 countersunk screws. The stack under the head's top is 6.6 mm, which leaves 5.4 mm in the panel. The depth of the thread in these panels is not known.
- **Kube 8b / 10b / 12b:** take out the amp panel's top corner screw next to the port and fasten the case through its corner hole with an M4 x 20 pan-head tapping screw (not tried; the thread of KEF's panel screw is not known). Do not use the M4 x 42 screw from KEF's receiver kit: it is made for KEF's 27 mm tall receiver, and through this 5.3 mm case about 37 mm of it would go into the sub instead of 15 mm. Leave the two M3 holes open.

Assembly is C14's: start all six pads together and do not use the screws to pull the case shut.

## Checks

- Fusion: 12 intended rib contacts (0.520 mm³), no other interference with the 60 PCB reference bodies, 151 timeline items with no errors on reopening the archive.
- FreeCAD: the same two volumes and the same contact volume from an independent kernel.
- Mesh checks: tray and lid clear of the panel, of every part and of the plug; a solid ring round each M3 hole from panel to board; M3 x 12 and the corner screw pass freely; lid insertion path as C14.
- Sliced toolpaths ([rib contacts](rib-sections.csv)): one material, no support and no bridges in the tray; the land is solid on all 13 layers; both bores and the plug opening stay clear. Sliced rib contacts 0.037 to 0.049 mm at the ends and 0.046 to 0.059 mm at the centre, as C14.

These are geometry and toolpath checks. Nothing here has been on a flat-panel sub.
