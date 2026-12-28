# Farm tab - High Level Design

## Purpose

One place to run several Klipper printers from OrcaSlicer: see and control each one, give each
plate of a project its own printer, and send every plate to the right machine. It works with any
number of printers at once. The Device tab, including its Moonraker printer agent, holds a
connection to one selected printer, which is why this tab does not build on it.

## Printers

There is nothing to add by hand. `collect_farm_printers()` (`Utils/FarmPrinter.hpp`) takes the
visible printer presets whose host type is Moonraker and groups them by address, so presets for
several nozzle sizes of one machine are one printer.

Two facts about the machine are not in any preset and are set on its card, stored in the app config:

- `farm_nozzle`: the nozzle that is fitted. Plates are only offered presets for that size, and a
  plate sliced for another size is not started.
- `farm_bed_type`: the plate type given to project plates moved to that printer.

## Requests

Each printer has a `FarmWorker` thread that does everything concerning it in order: status, camera
picture, pause, upload, start. An unreachable printer delays only itself. The page never waits for
the network; it reads a copy of the worker's `View`. Nothing is polled while the tab is hidden and
no work is queued, unless this computer watches the farm. Destroying a worker cancels its request.

## Plates

A plate's printer and process are its `PlatePresetOverride` (see per-plate-printers.md), set through
`Plater::set_plate_presets()`, one undo step. Moving a plate to another printer also picks a process
that is compatible with it.

## Sending

"Send plates..." sends each sliced plate's G-code, run through its post-processing scripts, to its
own printer. A print is started only when all of these hold:

- the user chose "Send and start" and ticked that the beds are empty;
- the fitted nozzle is set and matches the plate;
- the printer, asked again right before the start, can take a print.

Klipper cannot tell whether the finished part is still on the bed, so nothing starts by itself when
a print ends. Further plates for the same printer wait on its card for "Start next", which asks for
an empty bed again. That list is kept in memory; the files themselves stay on the printer.

## Watching and alerts

"Alerts..." turns on watching for this computer (app config section `farm`). The workers then poll while
the tab is hidden too, and from startup, for as long as OrcaSlicer is open. It is off by default because
two computers watching the same printers would send everything twice.

`FarmPrintWatch` (`Utils/FarmWatch.hpp`) turns the stream of statuses into news, each reported once: a
print finished, was cancelled, failed, or paused without being asked to from here. An unreachable printer
is not news, as the print may well go on. News goes to a Discord webhook with the camera's picture; a
message that does not get through is tried again for ten minutes. The webhook address lets anyone post to
the channel, so it is kept out of the log.

## Camera checks

`FarmDetector` (`Utils/FarmDetector.hpp`) scores one camera picture against a picture of the empty bed,
for a part that came loose and for spaghetti. `FarmFailureWatch` smooths the scores of a print and
reports at most one warning and one failure. The detector is the one klipperfarm uses, and its test
compares the scores with klipperfarm's for the same pictures, so both must change together.

The checks are off by default, per printer. They compare fixed places in the picture, so they need a
camera that sees the bed at the same place during the whole print. On a machine that lowers its bed, or
when the light changes locally, a good print can look like a failure. That is also why a failure only sends an
alert unless "Pause the print" is turned on.

A loose part can only be judged when the baseline really was an empty bed: a baseline taken during a
print already contains the part. So it works for prints started from the Farm tab, where the user has
just confirmed that the bed is empty.
