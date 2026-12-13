/* The main boards this image is built for (make BOARD=...): what differs
 * between them, from cdj-nxs2-qemu's board models and the SoCs' manuals.
 * Both are SH-4A: the CDJ-2000's SH7763 and the XDJ-1000MK2's SH7724.
 * SCIF0..2 (0xFFE00000 on) and TMU0 (0xFFD80000) are at the same places on
 * both; DRAM, the clock and the Ethernet and USB blocks are not.  Plain
 * #defines: start.S includes it too. */
#pragma once

#if defined(BOARD_XDJ1000MK2)
#define BOARD_NAME          "XDJ-1000MK2"
#define BOARD_PCLK_HZ       41666667        /* the peripheral clock: TMU0 ticks at a quarter of it */
#define BOARD_STACK_TOP     0x97FFFFC0      /* DRAM 0x08000000, 256 MB, through cached P1 */
#define BOARD_HEAP_TOP      0x96F00000      /* the two framebuffers above it (main/screen_lcdc.cpp) */
#define BOARD_ETH_BASE      0xA4600000u     /* the SH7724's EtherC/E-DMAC (RMII) */
#define BOARD_ETH_LMON_LOW  0               /* PSR.LMON reads 1 with a cable in */
/* As stock sets it up (read off a running deck, 2026-12-03): ECMR RE | TE |
 * RTM (bit 4: 100 Mbit/s), half duplex -- the PHY (RTL8201, 001C:C852) is
 * strapped to 100 Mbit/s half duplex with no autonegotiation; 2 KB FIFOs
 * each way (FDR 0x707, the soft reset leaves 0); frames up to 1518. */
#define BOARD_ETH_ECMR      0x00000070u
#define BOARD_ETH_FDR       0x00000707u
#define BOARD_ETH_RFLR      0x000005EEu
#define BOARD_ETH_KEEP_MAC  1               /* stock leaves the unit's own MAC in MAHR/MALR */
#define BOARD_USB_BASE      0xA4D90000u     /* the second USB block: the stick port */
#define BOARD_SHELL_USB_BASE 0xA4D80000u    /* USB0, in function mode: the rear port, where stock
                                              enumerated the HID shell (main/hidshell.cpp) */
#define BOARD_PANEL_FRAME   32              /* the panel CPU's frame, sync 0x8F last */
#define BOARD_HAS_DSP       1               /* a C6747: dsp/audio_c6747.s, booted through its host port */
#define BOARD_HAS_BLACKFIN  0               /* the SH7724 drives the LCD itself (its LCDC) */
/* The tempo slider: bytes 4-5 against mid travel.  ⚠ The emulator's XDJ
 * model fills no centre reference in bytes 6-7 (its CDJ-2000 model does);
 * where the real panel reports the slider is not checked yet. */
#define BOARD_TEMPO_CENTRE_REF 0
#elif defined(BOARD_XDJ700)
/* The XDJ-700: the same SH7724 as the XDJ-1000MK2, so the clock, DRAM map,
 * Ethernet and LCDC are identical (and it builds the SH7724 family code,
 * BOARD_SH7724, from the Makefile).  Its two USB controllers swap roles
 * against the MK2's: USB0 (0xA4D80000) is the host for the front USB-A
 * stick port, and the rear port's HID shell is on USB1 (0xA4D90000), with
 * the MK2's pipe setup (found on a real deck by Ben Versluis, PR #2).  The
 * MK2's USB1 DMA read path (main/usb.cpp) stays MK2-only; here the stick is
 * read by the CPU. */
#define BOARD_NAME          "XDJ-700"
#define BOARD_PCLK_HZ       41666667
#define BOARD_STACK_TOP     0x97FFFFC0
#define BOARD_HEAP_TOP      0x96F00000
#define BOARD_ETH_BASE      0xA4600000u
#define BOARD_ETH_LMON_LOW  0
#define BOARD_ETH_ECMR      0x00000070u
#define BOARD_ETH_FDR       0x00000707u
#define BOARD_ETH_RFLR      0x000005EEu
#define BOARD_ETH_KEEP_MAC  1
#define BOARD_USB_BASE      0xA4D80000u     /* USB0, host: the front stick port */
#define BOARD_SHELL_USB_BASE 0xA4D90000u    /* USB1, function: the rear port's HID shell */
#define BOARD_PANEL_FRAME   32
#define BOARD_HAS_DSP       1
#define BOARD_HAS_BLACKFIN  0
#define BOARD_TEMPO_CENTRE_REF 0
#else
#define BOARD_CDJ2000       1
#define BOARD_NAME          "CDJ-2000"
#define BOARD_PCLK_HZ       54000000
#define BOARD_STACK_TOP     0xA7FFFFC0      /* DRAM 0x04000000, 64 MB, through P2 */
#define BOARD_HEAP_TOP      0xA7F00000
#define BOARD_ETH_BASE      0xFEF00000u
#define BOARD_ETH_LMON_LOW  1               /* PSR.LMON reads 0 with a cable in on the SH7763 boards */
#define BOARD_ETH_ECMR      0x00000062u     /* RE | TE | full duplex */
#define BOARD_ETH_KEEP_MAC  0
#define BOARD_USB_BASE      0xFE400000u
#define BOARD_PANEL_FRAME   24
#define BOARD_HAS_DSP       1
#define BOARD_HAS_BLACKFIN  1
#define BOARD_TEMPO_CENTRE_REF 1            /* bytes 4-5 against the centre reference in 6-7 */
#endif
