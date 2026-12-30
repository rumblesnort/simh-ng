/* miata_syslist.c: Alpha device list for Miata (PWS 433au/500au)

   Copyright (c) 2003-2006, Robert M Supnik

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
   ROBERT M SUPNIK BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   Except as contained in this notice, the name of Robert M Supnik shall not be
   used in advertising or otherwise to promote the sale, use or other dealings
   in this Software without prior written authorization from Robert M Supnik.
*/

#include "alpha_defs.h"

extern DEVICE cpu_dev;
extern DEVICE tlb_dev;
extern DEVICE ev5pal_dev;
extern DEVICE bcache_dev;
extern DEVICE cia_dev;
extern DEVICE isa_dev;
extern DEVICE rtc_dev;
extern DEVICE tti_dev;
extern DEVICE com2_dev;
extern DEVICE rom_dev;
extern DEVICE dka_dev;
extern DEVICE tu_dev;
extern DEVICE tz_dev;
extern DEVICE fd_dev;
extern DEVICE ide_dev;
extern DEVICE sb_dev;
extern DEVICE digi_dev;
extern DEVICE kbd_dev;
extern DEVICE vga_dev;
extern DEVICE kz_dev;
extern DEVICE hsz_dev;
extern DEVICE hostfs_dev;
extern DEVICE mser_dev;

/* SCP data structures and interface routines

   sim_name             simulator name
   sim_devices          array of pointers to simulated devices
*/

char sim_name[] = "Miata";

DEVICE *sim_devices[] = { 
    &cpu_dev,
    &tlb_dev,
    &ev5pal_dev,
    &bcache_dev,
    &cia_dev,
    &isa_dev,
    &rtc_dev,
    &tti_dev,
    &com2_dev,
    &rom_dev,
    &dka_dev,
    &tu_dev,
    &tz_dev,
    &fd_dev,
    &ide_dev,
    &sb_dev,
    &digi_dev,
    &kbd_dev,
    &vga_dev,
    &kz_dev,
    &hsz_dev,
    &hostfs_dev,
    &mser_dev,
    NULL
    };

