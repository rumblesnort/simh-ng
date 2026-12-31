/* alpha_digi.h: Clean-room HLE DigiBoard FEP5 multiport serial interface

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#ifndef ALPHA_DIGI_H_
#define ALPHA_DIGI_H_

#include "alpha_defs.h"

extern DEVICE digi_dev;

t_bool digi_io_is_port (uint32 port);
uint32 digi_io_rd (uint32 port);
void   digi_io_wr (uint32 port, uint32 val);

t_bool digi_mem_is_addr (uint32 addr);
uint8  digi_mem_rd_byte (uint32 addr);
void   digi_mem_wr_byte (uint32 addr, uint8 val);

#endif /* ALPHA_DIGI_H_ */
