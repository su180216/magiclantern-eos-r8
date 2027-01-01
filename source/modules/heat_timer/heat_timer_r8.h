/** Canon EOS R8 1.5.0 constants for the "Movie > Heat timer" port.
 *
 * WHERE THESE COME FROM
 * ---------------------
 * The feature is ported from the R6 1.9.0 Magic Lantern fork
 *   https://github.com/simoneluconi/magiclantern-eosr
 *   src/heat_timer.c, platform/R6.190/consts.h (HEAT_TABLE_*), docs/r6/OVERHEAT.md
 * where the table was located in the R6 1.9.0 ROM and the option was tested
 * on one R6 body.
 *
 * STATUS FOR R8 1.5.0: NOT CALIBRATED
 * ----------------------------------
 * The decrypted R8 1.5.0 ROM was inspected (records under
 * r8_ml_continue/rom_150_decrypted/), but the R8 time-based heat model has
 * NOT been located.  The R6 24 x 0x2C table layout does not exist in R8:
 * no 24-row table with small 5-byte keys was found in any ROM record, and
 * R6's table address 0xE0D9CEA4 is executable code in R8.  What was found
 * is R8's generic max-record-time function 0xE07CFC46 (HFR 120/100 fps ->
 * 30 min, HFR 180/150/240/200 fps -> 20 min, default 2 h).  It does NOT
 * explain the published 4K 59.94p ~30 min limit, and scaling its 2 h
 * default would also change non-thermal clip limits, so it is NOT used.
 * The R6 address, row contents and seconds table MUST NOT be reused.  The
 * R8 has different movie modes and its published limits differ
 * (4K 59.94p ~30 min, 4K 29.97p unlimited, HFR 179.82p ~20 min,
 * HFR 119.88p ~30 min).  HEAT_TABLE_ADDR therefore stays 0: the module
 * builds and installs the menu entry, but it refuses to patch anything
 * until a real R8 heat table or heat-budget model has been proven.
 *
 * How to calibrate (see docs/R8_HEAT_TIMER_PORT.md for the full procedure):
 *   1. Run the read-only probe (Debug > "Heat timer: probe R8 ROM") or the
 *      PC tool tools/find_r8_heat_table.py on gang100.bin.
 *   2. Confirm the table address, row count, stride, standby/recording
 *      offsets, stop/drain bytes and every row's {standby, recording}
 *      seconds against the R8 1.5.0 disassembly / camera behaviour.
 *   3. Fill HEAT_TABLE_ADDR and HEAT_TABLE_SECONDS below.  The rows and
 *      offsets are compile-time assumptions until then.  Do not assume the
 *      R6 0x2C layout: R8 may use different rows, units or a budget in RAM.
 *   4. Rebuild, then verify on a real R8 that 2x halves the drain and that
 *      "Canon" restores the stock table, before trusting it.
 *
 * SAFETY: the option only scales Canon's time-based heat table.  Canon's
 * temperature sensor thresholds, stop flags, warning levels and shutdown
 * logic are not changed by this module.
 */

#ifndef _heat_timer_r8_h_
#define _heat_timer_r8_h_

/* -------------------------------------------------------------------------
 * R8 1.5.0 Canon movie heat table.
 *
 * HEAT_TABLE_ADDR == 0 means "not calibrated": heat_timer.c will not read or
 * patch any ROM.  Set it only after locating the table in the R8 1.5.0 ROM.
 * ---------------------------------------------------------------------- */
#define HEAT_TABLE_ADDR         0x00000000u

/* Layout, from the R6 1.9.0 implementation (DIGIC X heat model).  ASSUMED
 * to be the same on R8 1.5.0; verify on gang100.bin before enabling. */
#define HEAT_TABLE_ROWS         24
#define HEAT_TABLE_ROW_SIZE     0x2C

/* Per row, two 8-byte parts: seconds (u32), stop flag (+4), drain (+6),
 * followed by one spare byte.  Only the u32 seconds are patched. */
#define HEAT_TABLE_STANDBY      0x08
#define HEAT_TABLE_RECORDING    0x10

/* Canon's seconds per row, {standby, recording}, checked before patching.
 * PLACEHOLDER: all zeros means "not calibrated".  If HEAT_TABLE_ADDR is set
 * without filling this table, heat_table_is_canon() fails safely with
 * E_PATCH_OLD_VALUE_MISMATCH and nothing is patched.
 *
 * R6 1.9.0 for reference only (do NOT use on R8):
 *   { 4500, 4500 }, { 33000, 33000 }, { 1800, 1798 }, { 3600, 2400 },
 *   { 4800, 3000 }, { 3900, 2700 }, { 7500, 7500 }, { 2700, 2100 },
 *   { 3900, 3300 }, { 2700, 2100 }, { 3900, 3300 }, { 4500, 1798 },
 *   { 3600, 2400 }, { 9600, 3000 }, { 7500, 2700 }, { 7500, 7500 },
 *   { 4200, 2100 }, { 3900, 3300 }, { 4200, 2100 }, { 3900, 3300 },
 *   { 3900, 2700 }, { 2700, 2100 }, { 12000, 12000 }, { 23100, 23100 }
 */
#define HEAT_TABLE_SECONDS { \
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, \
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, \
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, \
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, \
}

/* Largest patched value.  On R6, 0xE04E95D6/0xE04E965C compute the remaining
 * time as budget * seconds / 0xFFFF in 32 bits, which stays below 2^31 up to
 * 0x7FFF s; the drain per second is then at least 2, never 0.  Rows already
 * above it are left unchanged.  ASSUMED for R8: verify the same formula in
 * R8 1.5.0 before relying on the cap. */
#define HEAT_TABLE_SECONDS_MAX  0x7FFF

#if HEAT_TABLE_ADDR != 0
#  if (HEAT_TABLE_ADDR & 0xFF000000u) != 0xE0000000u
#    error "HEAT_TABLE_ADDR must be a ROM0 (0xE0xxxxxx) address on R8"
#  endif
#endif

#endif /* _heat_timer_r8_h_ */
