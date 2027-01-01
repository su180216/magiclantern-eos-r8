=======
d10_709
=======

CLog3 direct-recorded BT.709 10bit 4:2:2 mode for Canon EOS R8 firmware 1.5.0 (RAM only).

:Author: R8 ML 10bit 709 direct research
:License: GPL v2
:Summary: CLog3 + official BT.709 conversion cube with per-take MP4 colr tag rewrite

Applies the pre-converted Canon official CLog3-to-BT709 WideDR cube from
ML/LUT/clog3_709.lut while enabled, and rewrites only clips recorded with the
mode ON from their CLog3 colr (nclx) tag to BT.709 on file close. Off or reboot
restores stock cube mappings. Non-log and unknown tags are never written.
