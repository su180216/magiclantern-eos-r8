=======
heatbyp
=======

EOS R8 firmware 1.5.0 overheat protection bypass (RAM only, reboot restores).

:Author: R8 ML heat research
:License: GPL v2
:Summary: Bypass Canon R8 1.5.0 overheat stop and power-off (RAM only)

This module overrides the published temperature status and temperature bar
through Canon's own EventProc handlers (the state+0x28/state+0x2C and
P+8/P+0xC override fields).  It also installs an optional 8-byte ROM-page
hook at the overheat power-off dialog entry so its timer argument is zero.

Warning: this hides real thermal protection.  Nothing is written to flash;
a reboot (or switching the option off) restores the stock protection.
Use at your own risk.
