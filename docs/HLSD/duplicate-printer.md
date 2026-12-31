# Duplicate printer

**Duplicate printer**, in the title bar of the sidebar's printer section, copies the selected printer with every nozzle size, the
processes that fit it and the visible filaments made for it. The copies are user presets that don't inherit from the built-in profile, so
neither a profile update nor a nozzle change leads back to it. `PresetBundle::duplicate_printer()` does the work.

## Layout of a copy

```
"My Voron - All nozzles"           machine/base/   root, printer_model = its own name
   ├─ "My Voron 0.4 nozzle"        machine/        printer_model = "My Voron"
   └─ "My Voron 0.6 nozzle"        machine/        printer_model = "My Voron"
"All processes @My Voron"          process/base/   root, fits the shared printer
   └─ "0.20mm Standard @My Voron"  process/        fits the nozzle sizes that the original fits
"Some PLA @My Voron"               filament/base/  root
```

- The nozzle selector lists the presets that share a `printer_model`, so a model of its own keeps nozzle changes inside the copy, and
  another one keeps the shared printer out of the selector.
- A preset that inherits from a user root stores only its differences, and `save_current_preset()` reloads those presets when the root is
  saved. Editing the shared printer or process therefore changes every preset below it that has no value of its own.
- A preset that fits the shared printer also fits every nozzle size, through `is_compatible_with_parent_printer()`. A filament lists the
  shared printer only if it fits every nozzle size.

## What is copied

- The source is the selected preset. If it comes from a built-in printer, by inheritance or because an imported profile names the same
  `printer_model` and `printer_variant`, all nozzle sizes of that built-in printer are copied and the source's changes are applied to them.
  G-code always carries over. Any other setting that the vendor sets differently per nozzle size changes only for the source's own size.
- If it comes from no built-in printer, the user presets with the same `printer_model` are copied, so a copy can be copied again.
- A process or filament without a list of printers or a condition fits every printer and isn't copied.
- The bed model and texture are looked up by the built-in model. The files are copied to `printer_beds/` in the data folder and set as the
  custom bed.

## Limits

- Bambu Lab printers are refused, because AMS and device features depend on the vendor of `printer_model`.
- Built-in processes that are matched by a condition, as Prusa's are, also fit the copy and stay listed next to the copied ones.
