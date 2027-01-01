==========
heat_timer
==========

Movie > Heat timer for Canon EOS R8 1.5.0, ported from the R6 1.9.0
Magic Lantern fork (``simoneluconi/magiclantern-eosr``).

:Author: R8 ML heat_timer port
:License: GPL v2
:Summary: Slow down Canon's time-based movie overheat timer

R8 1.5.0 STATUS: NOT CALIBRATED
===============================

No R8 ROM dump (``gang100.bin``) was available when this module was built
and no public R8 heat-table address was found.  The module therefore builds
and shows the Movie menu entry with an ``R8 table needed`` warning and
patches **nothing**.  The R6 address and R6 seconds must not be reused on
the R8.  See ``docs/R8_HEAT_TIMER_PORT.md`` in the source tree for the
calibration procedure.

What the option does (once calibrated)
======================================

Canon keeps a time-based "heat budget" per movie mode, separate from the
real temperature sensors.  Its seconds come from a ROM table (24 rows on
R6; standby seconds at ``+0x08`` and recording seconds at ``+0x10`` in each
row).  The Heat timer option multiplies both seconds of every row by 2, 3
or 4, so the budget drains more slowly.  Canon's stop flags, decision logic,
temperature thresholds and warning / stop / shutdown behaviour are not
touched.  Selecting ``Canon`` restores the original table.

Menu
====

Movie menu:

* ``Heat timer`` - ``Canon`` / ``2x`` / ``3x`` / ``4x``.  Only selectable
  while not recording.

Debug menu:

* ``Heat timer: probe R8 ROM`` - read-only scan of ROM0 for 24-row tables
  whose standby/recording seconds look plausible.  Writes candidates
  (address, mode keys, seconds and flag bytes) to
  ``ML/LOGS/HEAT_PROBE.LOG``.  It never patches anything.

Notes
=====

The implementation uses the multi-page MMU remap pool
(``mmu_reserve_pages_for_patches`` + ``apply_patches``) already present in
the R8 1.5.0 core.  Before patching it verifies every row still holds the
expected Canon seconds; a mismatch leaves the camera untouched and shows
the patch error.

This module is R8 1.5.0 specific.  Do not load it on another camera.
