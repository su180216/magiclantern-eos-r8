Gyro log for Gyroflow
=====================

Logs the EOS R8 gyro and accelerometer while Canon records video.

:Author: qemu-r8 project
:License: GPL
:Summary: Gyro log next to the video clip, as a Gyroflow GCSV file (EOS R8 1.5.0)

Menu ``Gyro``: auto log on REC (default ON), manual start/stop, calibrations,
and an advanced ROM timing-hook option (off by default).

Zero ROM patches by default: the HPTimer ISR reads IMU block 0xD9005000
directly; no MMU backup page or L2 section is reserved. Any container, codec,
resolution and frame rate yields a standard Gyroflow GCSV next to the clip
(MP4, MLV, MOV, RAW, M2TS, MPG). No match: timestamped GCSV under ML/LOGS/.

t=0 is the REC-start instant on the IMU clock. Frame-accurate readout
alignment needs the optional ROM hooks; otherwise leave the Gyroflow video
offset at 0 and fine-tune manually.

Do not load ``eislog.mo`` at the same time.
