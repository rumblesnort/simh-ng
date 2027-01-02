/* turbolaser_tlsb.c: TurboLaser 9-Slot System Bus (TLSB) & Top-Level I/O Router

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [TL-TM]        AlphaServer 8200/8400 System Technical Manual (EK-T8030-TM)
   - [KN8AE-TM]     KN8AE CPU Module Technical Reference (EK-KN8AE-TM)
   - [NETBSD-ALPHA] NetBSD/alpha sys/arch/alpha/tlsb/tlsbreg.h (register cross-ref)

   Implements the 9-slot 256-bit coherent TLSB backplane (nodes 0..8) at
   0xFF_8800_0000 + (node << 22):
     Node 0:    KN8AE EV5/EV56 CPU module (1 CPU active Stages 1-4; SMP-ready)
     Nodes 1-3: Empty (reserved for Stage 5 SMP KN8AE modules)
     Nodes 4-7: MS7CC ECC DRAM modules (dynamically partitioned from MEMSIZE)
     Node 8:    KFTIA Integrated I/O Adapter (TLDEV_DTYPE_KFTIA = 0x2020)
*/

#include "turbolaser_defs.h"
#include "alpha_hostfs.h"
#include "alpha_smp.h"
#include <string.h>

extern uint32 int_req[IPL_HLVL];
extern uint32 alpha_irq_dirty;
extern uint32 cpu_model;

#define TLSB_DBG_CSR    0x0001u
#define TLSB_DBG_IRQ    0x0002u

static DEBTAB tlsb_deb[] = {
    { "CSR", TLSB_DBG_CSR, "TLSB node CSR reads and writes" },
    { "IRQ", TLSB_DBG_IRQ, "TLSB interrupt summary & mask changes" },
    { NULL, 0 }
    };

typedef struct {
    uint32 tlber;
    uint32 tlvid;
    uint32 tlesr[4];
    uint32 tlilid[4];
    uint32 tlcpumask;
    uint32 tlintmask[4];
    uint32 tlintrsum[2];
    } TLSB_NODE_STATE;

static TLSB_NODE_STATE tlsb_nodes[TLSB_NUM_NODES];
static uint8 turbolaser_rom[ROMSIZE];
t_uint64 pyxis_int_mask = 0;

t_bool turbolaser_is_8200 (void)
{
return (cpu_model == MOD_TL_8200_5_440 || cpu_model == MOD_TL_8200_5_625) ? TRUE : FALSE;
}

/* Partition MEMSIZE across MS7CC nodes 4..7 dynamically so firmware & OSes
   observe authentic per-module ECC DRAM banks matching SET CPU <size>. */
t_uint64 turbolaser_tlsb_node_mem_bytes (uint32 node)
{
t_uint64 total = (t_uint64) MEMSIZE;
uint32 idx;
uint32 nbanks;
t_uint64 per_bank;

if (node < TLSB_NODE_MEM_FIRST || node > TLSB_NODE_MEM_LAST)
    return 0ULL;
idx = node - TLSB_NODE_MEM_FIRST;
if (total == 0ULL)
    return 0ULL;

/* AlphaServer 8200 uses up to 2 MS7CC slots (nodes 4..5); 8400 uses 4..7. */
if (turbolaser_is_8200 ()) {
    nbanks = (total >= (512ULL << 20)) ? 2u : 1u;
    }
else {
    if (total >= (1024ULL << 20))
        nbanks = 4u;
    else if (total >= (512ULL << 20))
        nbanks = 2u;
    else
        nbanks = 1u;
    }

if (idx >= nbanks)
    return 0ULL;
per_bank = total / nbanks;
if (idx == (nbanks - 1u))
    return total - (per_bank * (nbanks - 1u));
return per_bank;
}

/* Compute live TLDEV register for any TLSB node 0..8 [TL-TM] */
uint32 turbolaser_tlsb_read_tldev (uint32 node)
{
const ALPHA_CPUTAB *m = &alpha_cpu_tab[(cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u];
if (node >= TLSB_NUM_NODES)
    return TLDEV_DTYPE_NONE;

if (node == TLSB_NODE_CPU0) {
    uint32 dtype = (alpha_ncpus > 1u) ? TLDEV_DTYPE_KN8AE_D : TLDEV_DTYPE_KN8AE_S;
    uint32 rev = (m->cpu_type == 7u) ? 0x07u : 0x05u;   /* EV56 vs EV5 rev */
    uint32 bcache = 0x04u;                              /* 4 MB B-cache */
    return dtype | (rev << 16) | (bcache << 24);
    }
if (node >= TLSB_NODE_MEM_FIRST && node <= TLSB_NODE_MEM_LAST) {
    if (turbolaser_tlsb_node_mem_bytes (node) > 0ULL)
        return TLDEV_DTYPE_MS7CC | (0x01u << 16);
    return TLDEV_DTYPE_NONE;
    }
if (node == TLSB_NODE_KFTIA) {
    /* KFTIA Integrated I/O Adapter: DTYPE=0x2020, rev 1, Hose 0 present */
    return TLDEV_DTYPE_KFTIA | (0x01u << 16) | (0x01u << 24);
    }
return TLDEV_DTYPE_NONE;
}

static void tlsb_eval_irq (void)
{
uint32 pending = tlsb_nodes[TLSB_NODE_CPU0].tlintrsum[0] &
                 tlsb_nodes[TLSB_NODE_CPU0].tlintmask[0];
uint32 nv = (pending != 0u) ? 1u : 0u;
if (int_req[1] != nv) {
    int_req[1] = nv;
    alpha_irq_dirty = 1u;
    sim_debug (TLSB_DBG_IRQ, &tlsb_dev,
               "TLSB IRQ eval: sum=0x%08X mask=0x%08X -> IPL20=%u\n",
               tlsb_nodes[TLSB_NODE_CPU0].tlintrsum[0],
               tlsb_nodes[TLSB_NODE_CPU0].tlintmask[0], nv);
    }
}

void turbolaser_tlsb_set_irq (uint32 tlsb_irq_bit, t_bool active)
{
uint32 mask;
if (tlsb_irq_bit >= 32u)
    return;
mask = 1u << tlsb_irq_bit;
if (active)
    tlsb_nodes[TLSB_NODE_CPU0].tlintrsum[0] |= mask;
else
    tlsb_nodes[TLSB_NODE_CPU0].tlintrsum[0] &= ~mask;
tlsb_eval_irq ();
}

t_bool turbolaser_tlsb_read (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
t_uint64 rel;
uint32 node, off;
TLSB_NODE_STATE *ns;
uint32 tldev;

(void) lnt;
if (pa < TLSB_NODE_BASE || pa >= TLSB_NODE_END)
    return FALSE;

rel = pa - TLSB_NODE_BASE;
node = (uint32) (rel >> 22);
off = (uint32) (rel & 0x003FFFFFu);

if (node >= TLSB_NUM_NODES) {
    *val = 0ULL;
    return TRUE;
    }

tldev = turbolaser_tlsb_read_tldev (node);
ns = &tlsb_nodes[node];

if (tldev == TLDEV_DTYPE_NONE) {
    *val = 0ULL;
    return TRUE;
    }

switch (off) {
    case TLSB_REG_TLDEV:
        *val = (t_uint64) tldev;
        break;
    case TLSB_REG_TLBER:
        *val = (t_uint64) ns->tlber;
        break;
    case TLSB_REG_TLCNR:
        if (node >= TLSB_NODE_MEM_FIRST && node <= TLSB_NODE_MEM_LAST) {
            t_uint64 mb = turbolaser_tlsb_node_mem_bytes (node) >> 20;
            *val = (mb > 0ULL) ? (0x80000000ULL | (mb & 0xFFFFULL)) : 0ULL;
            }
        else if (node == TLSB_NODE_KFTIA) {
            *val = 0x80000001ULL;                       /* Hose 0 active */
            }
        else {
            *val = 0x80000000ULL;
            }
        break;
    case TLSB_REG_TLVID:
        *val = (t_uint64) ns->tlvid;
        break;
    case TLSB_REG_TLESR0: *val = (t_uint64) ns->tlesr[0]; break;
    case TLSB_REG_TLESR1: *val = (t_uint64) ns->tlesr[1]; break;
    case TLSB_REG_TLESR2: *val = (t_uint64) ns->tlesr[2]; break;
    case TLSB_REG_TLESR3: *val = (t_uint64) ns->tlesr[3]; break;
    case TLSB_REG_TLILID0: *val = (t_uint64) ns->tlilid[0]; break;
    case TLSB_REG_TLILID1: *val = (t_uint64) ns->tlilid[1]; break;
    case TLSB_REG_TLILID2: *val = (t_uint64) ns->tlilid[2]; break;
    case TLSB_REG_TLILID3: *val = (t_uint64) ns->tlilid[3]; break;
    case TLSB_REG_TLCPUMASK:
        *val = (t_uint64) ns->tlcpumask;
        break;
    case TLSB_REG_TLINTMASK0:
        *val = (t_uint64) ns->tlintmask[0];
        break;
    case TLSB_REG_TLINTMASK1:
        *val = (t_uint64) ns->tlintmask[1];
        break;
    case TLSB_REG_TLINTRSUM0:
        *val = (t_uint64) ns->tlintrsum[0];
        break;
    case TLSB_REG_TLINTRSUM1:
        *val = (t_uint64) ns->tlintrsum[1];
        break;
    case TLSB_REG_TLINTMASK2:
        *val = (t_uint64) ns->tlintmask[2];
        break;
    case TLSB_REG_TLINTMASK3:
        *val = (t_uint64) ns->tlintmask[3];
        break;
    case TLSB_REG_TLCPUID:
        *val = (t_uint64) ((node << 1) | 0u);
        break;
    case TLSB_REG_TLMEMSIZE:
        *val = turbolaser_tlsb_node_mem_bytes (node);
        break;
    case 0x2A40u:
        /* KFTIA Hose 0 presence / I/O port CSR (TL_KFT_HOSE0) [NETBSD-ALPHA] */
        *val = (node == TLSB_NODE_KFTIA) ? 0x00000006ULL : 0ULL;
        break;
    default:
        *val = 0ULL;
        break;
    }

sim_debug (TLSB_DBG_CSR, &tlsb_dev, "TLSB RD node=%u off=0x%04X -> 0x%016llX\n",
           node, off, (unsigned long long) *val);
return TRUE;
}

t_bool turbolaser_tlsb_write (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
t_uint64 rel;
uint32 node, off;
TLSB_NODE_STATE *ns;

(void) lnt;
if (pa < TLSB_NODE_BASE || pa >= TLSB_NODE_END)
    return FALSE;

rel = pa - TLSB_NODE_BASE;
node = (uint32) (rel >> 22);
off = (uint32) (rel & 0x003FFFFFu);

if (node >= TLSB_NUM_NODES || turbolaser_tlsb_read_tldev (node) == TLDEV_DTYPE_NONE)
    return TRUE;

ns = &tlsb_nodes[node];
sim_debug (TLSB_DBG_CSR, &tlsb_dev, "TLSB WR node=%u off=0x%04X <- 0x%016llX\n",
           node, off, (unsigned long long) dat);

switch (off) {
    case TLSB_REG_TLBER:
        ns->tlber &= ~((uint32) dat);                   /* W1C [TL-TM] */
        break;
    case TLSB_REG_TLVID:
        ns->tlvid = (uint32) dat;
        break;
    case TLSB_REG_TLESR0: ns->tlesr[0] &= ~((uint32) dat); break;
    case TLSB_REG_TLESR1: ns->tlesr[1] &= ~((uint32) dat); break;
    case TLSB_REG_TLESR2: ns->tlesr[2] &= ~((uint32) dat); break;
    case TLSB_REG_TLESR3: ns->tlesr[3] &= ~((uint32) dat); break;
    case TLSB_REG_TLILID0: ns->tlilid[0] = (uint32) dat; break;
    case TLSB_REG_TLILID1: ns->tlilid[1] = (uint32) dat; break;
    case TLSB_REG_TLILID2: ns->tlilid[2] = (uint32) dat; break;
    case TLSB_REG_TLILID3: ns->tlilid[3] = (uint32) dat; break;
    case TLSB_REG_TLCPUMASK:
        ns->tlcpumask = (uint32) dat;
        break;
    case TLSB_REG_TLINTMASK0:
        ns->tlintmask[0] = (uint32) dat;
        if (node == TLSB_NODE_CPU0) {
            pyxis_int_mask = (t_uint64) ns->tlintmask[0];
            tlsb_eval_irq ();
            }
        break;
    case TLSB_REG_TLINTMASK1:
        ns->tlintmask[1] = (uint32) dat;
        break;
    case TLSB_REG_TLINTMASK2:
        ns->tlintmask[2] = (uint32) dat;
        break;
    case TLSB_REG_TLINTMASK3:
        ns->tlintmask[3] = (uint32) dat;
        break;
    case TLSB_REG_TLIPIR:
        /* Stage 5 SMP IPI doorbell placeholder */
        if (dat != 0ULL)
            turbolaser_tlsb_set_irq (TLSB_IRQ_IPI, TRUE);
        else
            turbolaser_tlsb_set_irq (TLSB_IRQ_IPI, FALSE);
        break;
    default:
        break;
    }
return TRUE;
}

/* ======================================================================
   Flash ROM Backing Store (shared between ROMBASE and GBUS_FLASH_OFF)
   ====================================================================== */

t_bool turbolaser_rom_read (t_uint64 off, t_uint64 *val, uint32 lnt)
{
t_uint64 v = 0ULL;
uint32 i, nbytes = 1u << (lnt & 3u);
if (off >= ROMSIZE) {
    *val = 0xFFFFFFFFFFFFFFFFULL;
    return TRUE;
    }
for (i = 0u; i < nbytes && (off + i) < ROMSIZE; i++)
    v |= ((t_uint64) turbolaser_rom[off + i]) << (i * 8u);
*val = v;
return TRUE;
}

t_bool turbolaser_rom_write (t_uint64 off, t_uint64 dat, uint32 lnt)
{
uint32 i, nbytes = 1u << (lnt & 3u);
if (off >= ROMSIZE)
    return TRUE;
for (i = 0u; i < nbytes && (off + i) < ROMSIZE; i++)
    turbolaser_rom[off + i] = (uint8) ((dat >> (i * 8u)) & 0xFFu);
return TRUE;
}

t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
if (pa < ROMBASE || pa >= (ROMBASE + ROMSIZE))
    return FALSE;
return turbolaser_rom_write (pa - ROMBASE, val, lnt);
}

/* ======================================================================
   Top-Level Physical I/O Dispatch (ReadIO / WriteIO)
   ====================================================================== */

t_bool ReadIO (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
if (alpha_hostfs_read (pa, val, lnt))
    return TRUE;
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE))
    return turbolaser_rom_read (pa - ROMBASE, val, lnt);
if (pa >= DWLPB_BASE && pa < DWLPB_END)
    return turbolaser_dwlpb_read (pa, val, lnt);
/* Native DWLPX Node 8 Hose 0 physical window (0xC0_0000_0000..0xC3_FFFF_FFFF) */
if (pa >= 0x000000C000000000ULL && pa < 0x000000C400000000ULL)
    return turbolaser_dwlpx_read (pa, val, lnt);
if (pa >= TLSB_NODE_BASE && pa < TLSB_NODE_END)
    return turbolaser_tlsb_read (pa, val, lnt);
if (pa >= TLSB_GBUS_BASE && pa < TLSB_GBUS_END)
    return turbolaser_gbus_read (pa, val, lnt);
/* Real KN8AE GBUS MC146818 TOY/RTC offset (0xFF_9000_0000 + 0x2000_0000) [NETBSD-ALPHA] */
if (pa >= 0x000000FFB0000000ULL && pa < 0x000000FFB0002000ULL)
    return turbolaser_gbus_read (TLSB_GBUS_BASE + GBUS_CLOCK_OFF + (pa - 0x000000FFB0000000ULL), val, lnt);

sim_debug (TLSB_DBG_CSR, &tlsb_dev, "TLSB UNMAPPED RD pa=0x%010llX lnt=%u\n",
           (unsigned long long) pa, lnt);

*val = (lnt == L_BYTE) ? 0xFFULL :
       ((lnt == L_WORD) ? 0xFFFFULL :
       ((lnt == L_LONG) ? 0xFFFFFFFFULL : 0xFFFFFFFFFFFFFFFFULL));
return TRUE;
}

t_bool WriteIO (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
if (alpha_hostfs_write (pa, dat, lnt))
    return TRUE;
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE))
    return turbolaser_rom_write (pa - ROMBASE, dat, lnt);
if (pa >= DWLPB_BASE && pa < DWLPB_END)
    return turbolaser_dwlpb_write (pa, dat, lnt);
/* Native DWLPX Node 8 Hose 0 physical window (0xC0_0000_0000..0xC3_FFFF_FFFF) */
if (pa >= 0x000000C000000000ULL && pa < 0x000000C400000000ULL)
    return turbolaser_dwlpx_write (pa, dat, lnt);
if (pa >= TLSB_NODE_BASE && pa < TLSB_NODE_END)
    return turbolaser_tlsb_write (pa, dat, lnt);
if (pa >= TLSB_GBUS_BASE && pa < TLSB_GBUS_END)
    return turbolaser_gbus_write (pa, dat, lnt);
/* Real KN8AE GBUS MC146818 TOY/RTC offset (0xFF_9000_0000 + 0x2000_0000) [NETBSD-ALPHA] */
if (pa >= 0x000000FFB0000000ULL && pa < 0x000000FFB0002000ULL)
    return turbolaser_gbus_write (TLSB_GBUS_BASE + GBUS_CLOCK_OFF + (pa - 0x000000FFB0000000ULL), dat, lnt);
sim_debug (TLSB_DBG_CSR, &tlsb_dev, "TLSB UNMAPPED WR pa=0x%010llX dat=0x%llX lnt=%u\n",
           (unsigned long long) pa, (unsigned long long) dat, lnt);
return TRUE;
}

/* Headless server stubs for shared peripheral hooks */
void isa_set_irq_ext (uint32 irq, t_bool active)
{
(void) irq; (void) active;
}

static t_stat tlsb_reset (DEVICE *dptr)
{
uint32 n;
(void) dptr;
memset (tlsb_nodes, 0, sizeof (tlsb_nodes));
for (n = 0u; n < TLSB_NUM_NODES; n++) {
    tlsb_nodes[n].tlvid = n;
    }
tlsb_nodes[TLSB_NODE_CPU0].tlcpumask = 0x00000001u;
tlsb_nodes[TLSB_NODE_CPU0].tlintmask[0] = (1u << TLSB_IRQ_HOSE0) | (1u << TLSB_IRQ_GBUS_UART);
pyxis_int_mask = (t_uint64) tlsb_nodes[TLSB_NODE_CPU0].tlintmask[0];
int_req[1] = 0u;
alpha_irq_dirty = 1u;
return SCPE_OK;
}

static t_stat tlsb_show_nodes (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 n;
(void) uptr; (void) val; (void) desc;
for (n = 0u; n < TLSB_NUM_NODES; n++) {
    uint32 tldev = turbolaser_tlsb_read_tldev (n);
    uint32 dtype = tldev & 0xFFFFu;
    if (dtype == TLDEV_DTYPE_KN8AE_S || dtype == TLDEV_DTYPE_KN8AE_D)
        fprintf (st, "  TLSB node %u: KN8AE CPU (TLDEV=0x%08X)\n", n, tldev);
    else if (dtype == TLDEV_DTYPE_MS7CC)
        fprintf (st, "  TLSB node %u: MS7CC RAM %llu MB (TLDEV=0x%08X)\n",
                 n, (unsigned long long) (turbolaser_tlsb_node_mem_bytes (n) >> 20), tldev);
    else if (dtype == TLDEV_DTYPE_KFTIA)
        fprintf (st, "  TLSB node %u: KFTIA I/O Adapter (TLDEV=0x%08X)\n", n, tldev);
    }
return SCPE_OK;
}

static MTAB tlsb_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_NMO, 0, "NODES", NULL,
      NULL, &tlsb_show_nodes, NULL, "Display populated TLSB backplane nodes" },
    { 0 }
    };

static UNIT tlsb_unit = { UDATA (NULL, 0, 0) };
DEVICE tlsb_dev = {
    "TLSB", &tlsb_unit, NULL, tlsb_mod, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &tlsb_reset, NULL, NULL, NULL, NULL,
    DEV_DEBUG, 0, tlsb_deb, NULL, NULL, NULL, NULL, NULL, NULL
    };
