/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Constant tables of dect_phy, private to the module. Values: see ../gen_tables.py. */
#ifndef DECT_PHY_TABLES_H
#define DECT_PHY_TABLES_H

#include <stdint.h>

#define DECT_PHY_NCO_PERIOD 500u
#define DECT_PHY_FIR_PHASES 72u
#define DECT_PHY_FIR_TAPS 24u
#define DECT_PHY_ATAN_ENTRIES 257u

extern const int16_t dect_phy_nco[2u * DECT_PHY_NCO_PERIOD]; /* cos, sin pairs, Q14 */
extern const int16_t dect_phy_fir[DECT_PHY_FIR_PHASES][DECT_PHY_FIR_TAPS]; /* Q15 */
extern const int16_t dect_phy_atan[DECT_PHY_ATAN_ENTRIES];

#endif /* DECT_PHY_TABLES_H */
