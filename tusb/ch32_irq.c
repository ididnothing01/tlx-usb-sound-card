/* ch32_irq.c — IRQ glue for TinyUSB's stm32_fsdev dcd on CH32V203.
 *
 * fsdev_int_enable() enables all three USB vectors (35/36/58). This clone has
 * no CH32 BSP, so the vector→dcd wiring is ours:
 *   - USB_HP_CAN1_TX / USB_LP_CAN1_RX0 → dcd_int_handler(0)
 *   - USBWakeUp (58) → EXTI line-18 clear (mirrors the vendor stack; normally
 *     inert because we never configure EXTI18 as an interrupt source)
 *
 * Handlers use interrupt("machine"): xpack GCC 15.2 ignores WCH's
 * "WCH-Interrupt-fast" attribute and would emit plain `ret`, returning to a
 * garbage address. INTSYSCR (0x804) = 0 in startup, so software context save
 * is correct. See memory: ch32v203-usb-bringup-fixes.
 */
#include "tusb.h"
#include "ch32v20x.h"
#include "uac2_sink.h"

extern void dcd_int_handler(uint8_t rhport);

/* --- diagnostics (J3 bring-up): what has the USBD block actually seen? --- */
volatile uint32_t diag_irq_count;      /* LP IRQ entries                     */
volatile uint32_t diag_hp_count;       /* HP IRQ entries (IRQ 35)            */
volatile uint32_t diag_setup_seen;     /* SETUP packets handed to the stack  */
volatile uint32_t diag_setup_missed;   /* "Missed setup packet" branch taken */
volatile uint32_t diag_isr_done;       /* ISR exited normally (dcd returned) */
volatile uint32_t diag_ctr_loop_max;   /* peak iterations of the CTR drain loop */
volatile uint32_t diag_ctr_loop_hit;    /* times the CTR loop had to be force-cleared */
volatile uint32_t diag_susp;           /* SUSP interrupts (storm source after host gives up) */
volatile uint32_t diag_esof;           /* ESOF interrupts (storm source) */
volatile uint32_t diag_susp_latch;     /* suspends seen; >3 stops re-asserting FSUSP */

/* Counts TinyUSB assertion failures (TU_ASSERT/TU_VERIFY/TU_BREAKPOINT) and
 * records the evidence: ra (return address = call site + 4), and the pointer
 * a0 plus its bDescriptorType byte, which is what the SET_CONFIG assert
 * examines. Returns instead of halting, so a failing assert in the USB ISR no
 * longer kills the firmware silently. */
volatile uint32_t diag_assert_count;
volatile uint32_t diag_assert_ra;
volatile uint32_t diag_assert_a0;
volatile uint32_t diag_assert_b1;

void bridge_tusb_breakpoint( void )
{
    uint32_t ra_v, a0_v, b1_v;
    __asm__ volatile( "mv %0, ra" : "=r"( ra_v ) );
    __asm__ volatile( "mv %0, a0" : "=r"( a0_v ) );
    b1_v = 0u;
    if( a0_v != 0u )
    {
        b1_v = *(volatile const uint8_t *)( a0_v + 1u );
    }
    if( diag_assert_count == 0u )
    {
        diag_assert_ra = ra_v;
        diag_assert_a0 = a0_v;
        diag_assert_b1 = b1_v;
    }
    diag_assert_count++;
}
volatile uint32_t diag_istr_ever;      /* OR of every ISTR value observed    */
volatile uint32_t diag_istr_reset;     /* ISTR_RESET occurrences             */
volatile uint32_t diag_istr_ctr;       /* ISTR_CTR occurrences               */
/* SET_CONFIG path: which stages completed. If open_entry is set but open_exit
 * is not, the crash is inside dcd_edpt_open; if entry never appears, it is in
 * the config parse / hidd_open walk before endpoint allocation. */
volatile uint32_t diag_open_entry;     /* OR of (1 << ep_num) at edpt_open entry */
volatile uint32_t diag_open_exit;      /* OR of (1 << ep_num) at edpt_open exit  */
volatile uint32_t diag_open_fail;      /* OR of (1 << ep_num) at edpt_open assert */
volatile uint32_t diag_alive;          /* main-loop heartbeat counter */
volatile uint32_t diag_setcfg;         /* SET_CONFIG requests received (usbd.c) */
volatile uint32_t diag_setcfg_fail;    /* SET_CONFIG that failed -> STALL (-32)  */

#define USBD_ISTR (*(volatile uint32_t *)0x40005C44u)
#define CNTR_REG  ((volatile uint32_t *)0x40005C40u)
#define ISTR_RESET (1u << 10)
#define ISTR_CTR   (1u << 15)

void USB_HP_CAN1_TX_IRQHandler(void)  __attribute__((interrupt("machine")));
void USB_LP_CAN1_RX0_IRQHandler(void) __attribute__((interrupt("machine")));
void USBWakeUp_IRQHandler(void)       __attribute__((interrupt("machine")));

void USB_HP_CAN1_TX_IRQHandler(void)  {
    diag_hp_count++;
    dcd_int_handler(0);
#if EP4_PARK
    /* If a USBFS EP3 OUT completion is pending now, this J3 ISR just delayed
     * the USBFS ISR past the phone's EP4 IN poll (shared INT_ST/RX_LEN
     * hazard, see uac2_sink.c EP4_PARK). */
    j1_sink_j3_isr_done();
#endif
}

/* Raw UART trace: one byte, bounded wait, no printf/stdio/stack dependency.
 * Must be safe inside an ISR and after a fault. Gated off by default now that
 * USART1 is the main debug channel — the letters interleave with printf and
 * make the log unreadable. Build with -DBRIDGE_TRACE=1 when a hang needs the
 * last-character technique. */
#ifndef BRIDGE_TRACE
#define BRIDGE_TRACE 0
#endif

void diag_trace( char c )
{
#if BRIDGE_TRACE
    for( uint32_t guard = 200000u;
         guard && !( USART1->STATR & USART_FLAG_TC ); --guard )
    { }
    USART1->DATAR = (uint16_t)(uint8_t)c;
#else
    (void)c;
#endif
}

void USB_LP_CAN1_RX0_IRQHandler(void) {
    uint32_t istr = USBD_ISTR;             /* sample before the dcd clears it */
    diag_irq_count++;
    diag_istr_ever |= istr;
    if (istr & ISTR_RESET) diag_istr_reset++;
    if (istr & ISTR_CTR)   diag_istr_ctr++;
    if (istr & 0x0800u) diag_susp++;    /* U_ISTR_SUSP */
    if (istr & 0x0100u) diag_esof++;    /* U_ISTR_ESOF */

    /* STORM BREAKER (BRIDGE-DIAG) — values from fsdev_common.h, not memory.
     *   U_CNTR_ESOFM 0x0100, U_CNTR_SUSPM 0x0800,
     *   U_CNTR_FSUSP 0x0008, U_CNTR_LPMODE 0x0004
     * Mask only. DO NOT write ISTR here: ISTR is rc_w0 (clear by writing 0),
     * so a plain assignment like `ISTR = 0x0900` clears EVERY OTHER flag —
     * including pending CTR — and doing it before dcd_int_handler() makes the
     * dcd see ISTR==0 and process nothing. The dcd clears flags correctly on
     * its own with the ~mask idiom. Re-applied every interrupt because dcd
     * paths re-assert SUSP/FSUSP. Remove once SET_CONFIG works. */
    {
        *CNTR_REG &= ~( 0x0100u | 0x0800u );   /* ESOFM, SUSPM  off */
        *CNTR_REG &= ~( 0x0008u | 0x0004u );   /* FSUSP, LPMODE off */
    }
    diag_trace( 'I' );
    dcd_int_handler(0);
    diag_isr_done++;    /* proves the ISR RETURNED (no wedge inside the dcd) */
    diag_trace( 'o' );
#if EP4_PARK
    j1_sink_j3_isr_done();
#endif
}

void USBWakeUp_IRQHandler(void) {
    EXTI_ClearITPendingBit(EXTI_Line18);
    dcd_int_handler(0);
}
