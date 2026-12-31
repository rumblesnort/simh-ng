/* alpha_mser.h: Clean-room OX16PCI954 4-port 16550A PCI serial & USR56K modem

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   References:
     [NS16550A]   National Semiconductor PC16550D / NS16550A Datasheet
     [OX16PCI954] Oxford Semiconductor OX16PCI954 Quad UART Data Sheet
     [ITU-V250]   ITU-T Recommendation V.250 Serial Asynchronous AT Commands
     [PNP-SER10A] External Plug and Play Serial Device Specification 1.0a
     [USR-AT]     U.S. Robotics 56K External / Courier AT Command Reference
*/

#ifndef ALPHA_MSER_H_
#define ALPHA_MSER_H_

#include "alpha_defs.h"

#define MSER_NUM_PORTS      4u
#define MSER_PCI_VID        0x1415u
#define MSER_PCI_DID        0x9501u
#define MSER_PCI_SUBVID     0x1415u
#define MSER_PCI_SUBDID     0x0000u
#define MSER_PCI_REV        0x01u
#define MSER_PCI_CLASS      0x07u
#define MSER_PCI_SUBCLASS   0x00u
#define MSER_PCI_PROGIF     0x02u

extern DEVICE mser_dev;

/* Board wiring callback: assert/deassert shared PCI INTA# line */
void   alpha_mser_set_irq_cb (void (*cb)(t_bool asserted));
void   alpha_mser_init_pci (uint32 bar0_default, uint32 bar1_default, uint8 int_line);
t_bool alpha_mser_is_enabled (void);

/* Dynamic PCI slot relocation (FB-025) */
void   alpha_mser_set_slot_default (uint32 bus, uint32 dev);
void   alpha_mser_get_slot (uint32 *bus_out, uint32 *dev_out);
void   alpha_mser_set_slot_validator (t_bool (*cb)(uint32 bus, uint32 dev));
void   alpha_mser_set_slot_changed_cb (void (*cb)(uint32 bus, uint32 dev));

/* PCI configuration space (256 bytes, Function 0) */
uint32 alpha_mser_cfg_rd (uint32 reg, uint32 lnt);
void   alpha_mser_cfg_wr (uint32 reg, uint32 val, uint32 lnt);

/* PCI I/O BAR0 (32B: 4x8B 16550A) & BAR1 (32B: GIS at +0x00) */
t_bool alpha_mser_io_match (uint32 port);
uint32 alpha_mser_io_rd (uint32 port, uint32 lnt, t_bool *hit);
void   alpha_mser_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);

/* Direct port access helper for headless unit tests */
uint8  alpha_mser_port_rd (uint32 p, uint32 reg);
void   alpha_mser_port_wr (uint32 p, uint32 reg, uint8 val);
uint8  alpha_mser_gis (void);

#endif /* ALPHA_MSER_H_ */
