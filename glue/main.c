/* main.c — TLX USB sound card, mixed-stack build with UART debug.
 *
 *   J1 = USBFS block, PB6/PB7   -> vendor WCH USBFS stack, UAC2 asynchronous
 *                                  speaker + async feedback + HID media keys
 *                                  (the phone plugs in here; board A's role)
 *   J3 = USBD  block, PA11/PA12 -> TinyUSB (stm32_fsdev dcd), 05AC:1297 iPod
 *                                  (the car plugs in here; board B's role)
 *   UART = USART1, PA9 TX       -> the only log channel, 115200 8N1
 *
 * Audio flows phone -> J1 EP3 ISO OUT -> ring -> J3 EP 0x82 ISO IN -> car.
 * The two USB interrupts do not nest, and each side of the ring has a single
 * writer, so no lock guards it.
 *
 * App-side duties for the TinyUSB port (per dcd_stm32_fsdev.c header):
 *   - enable the 48 MHz USB clock source and the APB1 USB peripheral clock
 *     (the two RCC calls below; the vendor Set_USBConfig did the same)
 *   - call tud_init(0); pull-up, BTABLE, NVIC and bus-reset handling are in
 *     the dcd (fsdev_ch32.h glue)
 *   - pump tud_task() from the main loop, with gaps small enough not to stall
 *     enumeration: tud_task() runs at least every 10 ms (pump_ms below)
 *
 * Build prerequisites (see memory: ch32v203-usb-bringup-fixes):
 *   - SYSCLK 96 MHz from the 8 MHz HSE crystal on PD0/PD1; USBCLK = PLL/2
 *     -- IF HSE fails to start, the vendor fallback silently runs on HSI 8 MHz
 *     with NO working USB clock. The boot line below reports the real clock
 *     every boot so that failure is visible instead of silent.
 *   - INTSYSCR (CSR 0x804) = 0 and handlers use interrupt("machine")
 *   - Delay_Init() before USBFS_Device_Init() (J1 reset path reads p_us)
 *   - _write()'s UART TC wait is bounded (no hang even if UART uninitialized)
 *
 * PA15 drives the LED cathode (D1 anode is 3V3), so the LED is ACTIVE LOW.
 * PA15 lives in CFGHR (pins 8..15), NOT CFGLR (pins 0..7).
 */
#include "ch32v20x.h"
#include "debug.h"
#include "ch32v20x_usbfs_device.h"
#include "uac2_sink.h"
#include "tusb.h"
#include "hid_transport.h"
#include "audio_stream.h"
#include "ring.h"
#include "audio_source.h"
#include <stdio.h>

#define LED_ON()   ( GPIOA->BSHR = 1u << ( 15 + 16 ) )   /* low  = lit  */
#define LED_OFF()  ( GPIOA->BSHR = 1u << 15 )            /* high = dark */

static void led_init( void )
{
    RCC->APB2PCENR |= RCC_APB2Periph_GPIOA;
    GPIOA->CFGHR = ( GPIOA->CFGHR & ~( 0xFu << 28 ) ) | ( 0x3u << 28 );
    LED_OFF();
}

/* Delay `ms` in 10 ms slices, pumping tud_task() between slices so the
 * TinyUSB device stack is never left unserviced longer than 10 ms. */
static void pump_ms( uint32_t ms )
{
    for( uint32_t i = 0; i < ms / 10; i++ )
    {
        tud_task();
        ring_tick();      /* software clock for ring_is_active() */
        j1_sink_tick();   /* sends a pressed media key's release report */
        j1_hid_evt_poll();   /* prints J1 EP2/HID + set_alt events */
#if FB_LOG
        j1_fb_log_tick();    /* 100 ms ring-level + feedback diagnostic */
#endif
#if HID_ONLY || FORCE_HID
        j1_hid_test_tick();   /* forces one Play/Pause report every 5 s */
#endif
#if RING_SELFTEST
        /* Stand-in producer until J1 (M3) fills the ring for real. The pump
         * self-limits to exactly 44100 frames/s via a fractional carry, so
         * this runs at true real time — no overrun storm, no starvation. */
        audio_source_selftest_pump();
#endif
        Delay_Ms( 10 );
    }
}

/* Report the ACTUAL clock state from the registers, not from the
 * SystemCoreClock variable (which is a compile-time constant and lies when
 * the HSE fallback path runs). This is the boot line that would have caught
 * a silent HSE failure immediately. */
static void clock_report( void )
{
    RCC_ClocksTypeDef clk;
    RCC_GetClocksFreq( &clk );
    uint32_t ctlr   = RCC->CTLR;
    uint32_t cfgr0  = RCC->CFGR0;
    /* SWS[3:2]: 00=HSI 01=HSE 10=PLL (0x8, not 0xC — the raw register is the
     * authority; this label was wrong once and printed HSI for a live PLL). */
    uint32_t sws = cfgr0 & ( 3u << 2 );
    const char *src = sws == ( 2u << 2 ) ? "PLL" : sws == ( 1u << 2 ) ? "HSE" : "HSI";
    printf( "[clk] SYSCLK=%lu src=%s HSERDY=%lu PLLRDY=%lu CFGR0=%08lx\r\n",
            (unsigned long)clk.SYSCLK_Frequency, src,
            (unsigned long)( ( ctlr >> 17 ) & 1u ),
            (unsigned long)( ( ctlr >> 25 ) & 1u ),
            (unsigned long)cfgr0 );
}

int main( void )
{
    led_init();

    /* Must precede USBFS_Device_Init(): the J1 reset path calls Delay_Us(). */
    Delay_Init();

    /* Primary log channel: USART1 TX on PA9, 115200 8N1. All printf output
     * (this file's diag lines and the iAP stack's LOG_* lines) goes here. */
    USART_Printf_Init( 115200 );

    printf( "\r\n[boot] TLX bridge (J1: UAC2 speaker to the phone, J3: iPod to the car)\r\n" );
#if HID_ONLY || FORCE_HID
    printf( "[boot] HID test: Play/Pause forced every 5 s (HID_ONLY=%d NO_FB=%d)\r\n",
            HID_ONLY, NO_FB );
#endif
    clock_report();

    /* --- J1: USBFS on PB6/PB7, vendor stack: the phone side --- */
    j1_sink_init();            /* must precede USBFS_Device_Init(): the ISR
                                * runs into uac2_sink() the moment the stack
                                * is enabled and the pull-up is applied */
    USBFS_RCC_Init();          /* USBCLK = PLL/2 = 48 MHz, AHB clock on   */
    USBFS_Device_Init( ENABLE );

    /* --- J3: USBD on PA11/PA12, TinyUSB --- */
    RCC_USBCLKConfig( RCC_USBCLKSource_PLLCLK_Div2 );
    RCC_APB1PeriphClockCmd( RCC_APB1Periph_USB, ENABLE );

    ring_init();
    audio_source_init();

    tud_init( 0 );

    /* J3 becomes the iPod: iAP over HID. Identity: 05AC:1297 (iPhone 4). */
    hid_transport_init();

    printf( "[boot] USB stacks initialized\r\n" );

    /* J3 bring-up diagnostics. extern from tusb/ch32_irq.c and
     * (BRIDGE-DIAG) the dcd. */
    extern volatile uint32_t diag_irq_count, diag_istr_ever;
    extern volatile uint32_t diag_hp_count, diag_setup_seen, diag_setup_missed;
    extern volatile uint32_t diag_isr_done;
    extern volatile uint32_t diag_ctr_loop_max, diag_ctr_loop_hit;
    extern volatile uint32_t diag_susp, diag_esof, diag_susp_latch;
    extern volatile uint32_t diag_assert_count, diag_assert_ra;
    extern volatile uint32_t diag_assert_a0, diag_assert_b1;
    extern volatile uint32_t diag_istr_reset, diag_istr_ctr;
    extern volatile uint32_t diag_open_entry, diag_open_exit, diag_open_fail;
    extern volatile uint32_t diag_alive;
    extern volatile uint32_t diag_setcfg, diag_setcfg_fail;

    /* Print-on-change: quiet until any counter moves, then emit immediately.
     * The USB-side counters move exactly at the interesting moments (EP0
     * events, endpoint opens, SET_CONFIG), so the last line before silence
     * names the stage that killed it — even if printf dies right after. */
    uint32_t seen = 0;
    int seen_mtd = -1, seen_conn = -1;
    uint32_t loop_n = 0;
    uint32_t seen_iso = 0;

    while( 1 )
    {
        {
            extern void diag_trace( char c );
            diag_trace( '.' );   /* main-loop liveness, raw UART, no printf */
        }

        /* Fault check FIRST, before anything that can hang. If an exception
         * fired, Default_Fault_Handler recorded it; say so and stop trying. */
        extern volatile uint32_t g_fault[4];
        if( g_fault[3] == 0xDEADBEEFu )
        {
            printf( "!! FAULT mcause=%08lx mepc=%08lx mtval=%08lx\r\n",
                    (unsigned long)g_fault[0], (unsigned long)g_fault[1],
                    (unsigned long)g_fault[2] );
            g_fault[3] = 0;   /* report once */
        }

        uint32_t now = diag_irq_count ^ diag_istr_ever ^ diag_istr_reset ^
                       diag_istr_ctr ^ diag_open_entry ^ diag_open_exit ^
                       diag_open_fail ^ diag_setcfg ^ diag_setcfg_fail ^
                       diag_hp_count ^ diag_setup_seen ^ diag_setup_missed ^
                       diag_assert_count;
        int mtd  = (int) tud_mounted();
        int conn = (int) tud_connected();

        if( now != seen || mtd != seen_mtd || conn != seen_conn )
        {
            seen = now; seen_mtd = mtd; seen_conn = conn;
            diag_alive++;
            printf( "J3 irq=%lu hp=%lu setup=%lu miss=%lu istr=%04lx rst=%lu ctr=%lu "
                    "opE=%lx opX=%lx opF=%lx cfg=%lu cfgF=%lu alive=%lu "
                    "mtd=%d conn=%d sus=%d j1=%d\r\n",
                    (unsigned long)diag_irq_count,
                    (unsigned long)diag_hp_count,
                    (unsigned long)diag_setup_seen,
                    (unsigned long)diag_setup_missed,
                    (unsigned long)diag_istr_ever,
                    (unsigned long)diag_istr_reset,
                    (unsigned long)diag_istr_ctr,
                    (unsigned long)diag_open_entry,
                    (unsigned long)diag_open_exit,
                    (unsigned long)diag_open_fail,
                    (unsigned long)diag_setcfg,
                    (unsigned long)diag_setcfg_fail,
                    (unsigned long)diag_alive,
                    mtd, conn,
                    (int)tud_suspended(),
                    (int)USBFS_DevEnumStatus );
        }

        /* M5 probe: ISO IN path. Prints on change, so the first line after a
         * SET_INTERFACE alt=1 names the outcome (alloc/activate/arm) and the
         * isr/cb split answers whether .xfer_isr fires on this dcd. */
        {
            audio_stream_diag_t iso;
            audio_stream_diag( &iso );
            ring_stats_t rs;
            ring_get_stats( &rs );
            /* NOTE: nothing that moves at audio rate may appear in this
             * signature. isr_count/arm_ok increment ~1000x/s, so including
             * them makes the line print every loop iteration — and a ~110-char
             * line at 115200 baud costs ~9.5 ms, which starves the ring
             * (bench 2026-11-27: ur=73, one dropout per ~1.03 s, visible in
             * the capture as bursts of zeros). Only the STATE fields belong
             * here; the moving counters are printed by the 60-loop LIVE line.
             * This is the second time this bug appeared — first with ur/orr,
             * then with isr/arm. */
            uint32_t sig = iso.alloc_ok ^ iso.alloc_fail ^ iso.act_ok ^
                           iso.act_fail ^ iso.alt1_count ^ iso.alt0_count ^
                           iso.streaming;
            if( sig != seen_iso )
            {
                seen_iso = sig;
                printf( "ISO len=%u alloc=%lu/%lu act=%lu/%lu arm=%lu/%lu "
                        "isr=%lu cb=%lu alt1=%lu alt0=%lu str=%d\r\n",
                        (unsigned)iso.open_len,
                        (unsigned long)iso.alloc_ok, (unsigned long)iso.alloc_fail,
                        (unsigned long)iso.act_ok, (unsigned long)iso.act_fail,
                        (unsigned long)iso.arm_ok, (unsigned long)iso.arm_fail,
                        (unsigned long)iso.isr_count, (unsigned long)iso.cb_count,
                        (unsigned long)iso.alt1_count, (unsigned long)iso.alt0_count,
                        (int)iso.streaming );
            }
        }

        LED_ON();
        pump_ms( 500 );
        LED_OFF();
        pump_ms( 500 );

        /* LIVENESS PROBE: every ~60 loops (~60 s). Was 10 loops while chasing
         * the wedge; at 60 the log is a readable service log and still proves
         * the loop is alive. Errors (assert) print immediately via the
         * print-on-change line above. */
        if( ++loop_n % 60 == 0 )
        {
            ring_stats_t rs;
            ring_get_stats( &rs );
            j1_sink_diag_t j1;
            j1_sink_diag( &j1 );

            printf( "LIVE n=%lu isr_done=%lu setup=%lu miss=%lu cfg=%lu cfgF=%lu "
                    "ctrMax=%lu ctrHit=%lu susp=%lu esof=%lu assert=%lu ra=%08lx a0=%08lx b1=%lu mtd=%d conn=%d "
                    "ring lvl=%u%% ur=%lu orr=%lu\r\n",
                    (unsigned long)loop_n,
                    (unsigned long)diag_isr_done,
                    (unsigned long)diag_setup_seen,
                    (unsigned long)diag_setup_missed,
                    (unsigned long)diag_setcfg,
                    (unsigned long)diag_setcfg_fail,
                    (unsigned long)diag_ctr_loop_max,
                    (unsigned long)diag_ctr_loop_hit,
                    (unsigned long)diag_susp,
                    (unsigned long)diag_esof,
                    (unsigned long)diag_assert_count,
                    (unsigned long)diag_assert_ra,
                    (unsigned long)diag_assert_a0,
                    (unsigned long)diag_assert_b1,
                    (int)tud_mounted(), (int)tud_connected(),
                    (unsigned)rs.level_pct,
                    (unsigned long)rs.underrun, (unsigned long)rs.overrun );

            /* J1, on its own line. The packet histogram is the health check for
             * the isochronous pipe: f44/f45 should carry everything between
             * them, max must never exceed the 180 bytes the descriptor
             * promises, and a max of 64 would mean EP3 truncated the packet. */
            printf( "  J1 isr=%lu ep3=%lu pk=%lu max=%lu f44=%lu f45=%lu zlp=%lu oth=%lu fb=%ld sent=%lu "
                    "alt=%lu hid=%lu hd=%lu stall=%lu str=%d fb3=%d os=%d "
                    "ep2c=%02x ep2l=%u busy2=%u hidst=%u\r\n",
                    (unsigned long)j1.isr_in,
                    (unsigned long)j1.ep3_tok,
                    (unsigned long)j1.iso_pk,
                    (unsigned long)j1.iso_maxlen,
                    (unsigned long)j1.n44,
                    (unsigned long)j1.n45,
                    (unsigned long)j1.nzlp,
                    (unsigned long)j1.nother,
                    (long)j1.fb,
                    (unsigned long)j1.fb_sent,
                    (unsigned long)j1.alt1_count,
                    (unsigned long)j1.hid_keys,
                    (unsigned long)j1.hid_done,
                    (unsigned long)j1.stalls,
                    (int)j1.streaming,
                    (int)j1.fb3,
                    (int)j1.os_guess,
                    (unsigned)USBFSD->UEP2_TX_CTRL,
                    (unsigned)USBFSD->UEP2_TX_LEN,
                    (unsigned)USBFS_Endp_Busy[ DEF_UEP2 ],
                    (unsigned)USBFS_DevEnumStatus );
        }
    }
}
