Realtime 3D LUT / CLog2 tone curve
==================================

Two independent layers for the EOS R8 1.5.0 develop path.

:Author: qemu-r8 project
:License: GPL
:Summary: 25^3 colour cube LUT and 1D CLog3 -> CLog2 tone curve (EOS R8 1.5.0)

``Movie > Realtime 3D LUT`` replaces Canon's C-Log 3 25^3 "Lucky" colour cube
with a generated ``.lut`` from ``ML/LUT``. Colour layer only; verified on the
body. Affects C-Log 3 LiveView and video, not photos or RAW. A reboot restores
Canon's cube.

``Movie > CLog2 profile`` drives the 1D tone layer. The embedded 2048-byte
CLog3 -> CLog2 curve (overridable by ``ML/LUT/clog2.prof``) is written to the
develop 1D tone table. The target is resolved at runtime from the develop
pointer chain, or set manually via ``lvlut.tone.addr``; the toggle refuses to
write when no valid RAM pointer is found, and is blocked while recording.

See ``docs/REALTIME_LUT_CLOG2.md`` and ``analysis/CLOG2_ON_R8.md``.
