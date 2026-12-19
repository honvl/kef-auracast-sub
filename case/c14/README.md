# AuracastSub C14 • Six press joints

[Complete C14 print](AuracastSub-C14-020.3mf) · [STEP shells](C14-shell.step)

Use both C14 halves together. The two additional joints grip the middle of the long seams. Gold marks the six pads in the illustration. The parts print in one model material.

![C14 press pads and shell layout](C14.png)

## What changed

C13 notch 2 could open slightly along the middle of the long seam. C14 keeps C13’s 1.60 mm PCB spacing, connector, fastener locations and support removal bevel. It eliminates the rib pointing outward at each end pad and reduces the other two ribs’ nominal interference from 0.08 to 0.05 mm. The new pair of pads near the centre has 0.06 mm interference along the length of the seam. Each pad has 0.24 mm clearance to its outer pocket wall. This is designed to limit outward pressure.

The case measures 31.60 × 59.56 × 6.60 mm, adding 0.90 mm per side for the centre joints. Check KC62 rim clearance and nearby cable clearance on other KEF panels. Physical closure, retention, long-term creep and installed clearance need testing.

## Printing

Open the project at 100% scale with both outer faces down. Bambu Studio P1S, 0.4 mm nozzle, PLA Basic, 0.20 mm layers, three walls. Use dedicated Bambu Support for PLA in the second AMS position for the zero-gap interface. The slice estimates 30 min 7 s, 9.22 g PLA Basic and 0.62 g support filament including purge. Once cool, peel the support block from the bevel on the connector recess. Leave the ribs intact.

The KC62 raised mount uses the integrated plate alone. Only the matching flat two-hole pattern uses [the extra rings](C14-flat-rings-010.3mf). Leave all unused mounting holes open.

## Assembly

With Rev C components toward the tray and the header through the square cutout, support the perimeter and keep the pins free. Align the two halves level. Start all six pads before seating any one corner. Press both midpoints down together, then work evenly toward the ends. Check for a continuous seam after letting go. Stop if the seam springs open, the PCB bows or the plastic turns white. Do not use mounting screws to pull the case shut.

Fusion found 12 intended rib contacts, no other interference with the 60 PCB reference bodies, and zero timeline errors on reopening. [Sliced contacts](rib-sections.csv) range from 0.037 to 0.049 mm at the ends and 0.046 to 0.059 mm at the centre. Bambu generated two material changes and the support interface stayed within the connector recess. These are geometry and toolpath checks, not a measured closing force.

For the previous C13 tray only, [the notch 1 lid](../c13/C13-light-lid-only-020.3mf) provides a lower-pressure comparison using the original four joints. It uses 4.21 g of PLA Basic and takes about 14 minutes without supports. It may have less pull-off resistance, especially on a reused tray.

