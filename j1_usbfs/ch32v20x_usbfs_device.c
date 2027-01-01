/********************************** (C) COPYRIGHT *******************************
* File Name          : ch32v20x_usbfs_device.c
* Author             : WCH
* Version            : V1.0.0
* Date               : 2022/08/20
* Description        : This file provides all the USBFS firmware functions.
*********************************************************************************
* Copyright (c) 2021 Nanjing Qinheng Microelectronics Co., Ltd.
* Attention: This software (modified or not) and binary are used for 
* microcontroller manufactured by Nanjing Qinheng Microelectronics.
*******************************************************************************/


/* J1 (USBFS) device stack for the phone-facing side of the bridge.
 *
 * This is WCH's USBFS device stack from the EVT's SimulateCDC example, with
 * the CDC/UART plumbing removed and replaced by:
 *
 *   EP1 IN   isochronous feedback      -> j1_sink.c
 *   EP2 IN   interrupt, HID consumer   -> j1_sink.c
 *   EP3 OUT  isochronous audio         -> j1_sink.c
 *   EP0      UAC2 + HID class requests -> j1_sink.c
 *
 * The control-endpoint logic (descriptor chunking, address, configuration,
 * status, halt) is WCH's, kept as written. The interrupt handler was
 * rewritten rather than patched in place so that no CDC path remains; see
 * the comments in USBFS_IRQHandler() for the one deliberate change to the
 * interrupt ordering. */

#include "ch32v20x_usbfs_device.h"
#include "uac2_sink.h"

/*******************************************************************************/
/* Variable Definition */
/* Global */
const    uint8_t  *pUSBFS_Descr;

/* Setup Request */
volatile uint8_t  USBFS_SetupReqCode;
volatile uint8_t  USBFS_SetupReqType;
volatile uint16_t USBFS_SetupReqValue;
volatile uint16_t USBFS_SetupReqIndex;
volatile uint16_t USBFS_SetupReqLen;
/* CH32V20x USBFS erratum (TinyUSB #4246): an IN transfer completing on any
 * non-EP0 endpoint between a host-to-device SETUP and its status stage makes
 * the SIE treat that completion as the status stage - from then until the
 * next SETUP the SIE mis-answers data endpoints (our EP2 polls got
 * zero-length status-stage packets instead of the armed HID report; Android
 * bind-time control writes trigger it, Linux-PC hosts never send them).
 * Workaround per TinyUSB #4246: hold the non-iso IN endpoints at NAK for the
 * duration of host-to-device control transfers, release at the status
 * stage / stall / reset. */
static uint8_t usbfs_hold_ep4, usbfs_hold_ep2;

/* USB Device Status */
volatile uint8_t  USBFS_DevConfig;
volatile uint8_t  USBFS_DevAddr;
volatile uint8_t  USBFS_DevSleepStatus;
volatile uint8_t  USBFS_DevEnumStatus;

/* Endpoint Buffer */
__attribute__ ((aligned(4))) uint8_t USBFS_EP0_Buf[ DEF_USBD_UEP0_SIZE ];
__attribute__ ((aligned(4))) uint8_t USBFS_EP4_Buf[ DEF_USBD_ENDP1_SIZE ];
__attribute__ ((aligned(4))) uint8_t USBFS_EP2_Buf[ DEF_USBD_ENDP2_SIZE ];
__attribute__ ((aligned(4))) uint8_t USBFS_EP3_Buf[ DEF_USBD_ENDP3_SIZE ];

/* USB IN Endpoint Busy Flag */
volatile uint8_t  USBFS_Endp_Busy[ DEF_UEP_NUM ];

/******************************************************************************/
/* Interrupt Service Routine Declaration*/
void USBFS_IRQHandler(void) __attribute__((interrupt("machine")));

void USBFS_RCC_Init( void )
{
    RCC_ClocksTypeDef RCC_ClocksStatus={0};
    RCC_GetClocksFreq(&RCC_ClocksStatus);
    if( RCC_ClocksStatus.SYSCLK_Frequency == 144000000 )
    {
        RCC_USBCLKConfig( RCC_USBCLKSource_PLLCLK_Div3 );
    }
    else if( RCC_ClocksStatus.SYSCLK_Frequency == 96000000 ) 
    {
        RCC_USBCLKConfig( RCC_USBCLKSource_PLLCLK_Div2 );
    }
    else if( RCC_ClocksStatus.SYSCLK_Frequency == 48000000 ) 
    {
        RCC_USBCLKConfig( RCC_USBCLKSource_PLLCLK_Div1 );
    }
#if defined(CH32V20x_D8W) || defined(CH32V20x_D8)
    else if ( RCC_ClocksStatus.SYSCLK_Frequency == 240000000 && RCC_USB5PRE_JUDGE() == SET )
    {
        RCC_USBCLKConfig( RCC_USBCLKSource_PLLCLK_Div5 );
    }
#endif
    RCC_AHBPeriphClockCmd( RCC_AHBPeriph_USBFS, ENABLE );
}

/*********************************************************************
 * @fn      USBFS_Device_Endp_Init
 *
 * @brief   Initializes USB device endpoints.
 *
 * @return  none
 */
void USBFS_Device_Endp_Init( void )
{
    /* J1 endpoint plan. On this block only EP3 can take a packet larger than
     * 64 bytes, so the 180-byte isochronous audio has to live there.
     *
     *   EP4 IN   0x84  isochronous, feedback (4 bytes, or 3 for macOS on FS)
     *   EP2 IN   0x82  interrupt,   HID consumer report (2 bytes)
     *   EP3 OUT  0x03  isochronous, audio from the phone (<= 180 bytes)
     *
     * Feedback was moved EP1 -> EP4 (2026-12-31 bisect): while EP1 iso IN
     * feedback was armed and completing at 1 kHz, an armed EP2 IN (TX_CTRL
     * reads AUTO_TOG|ACK) was NAKed by the SIE forever; without EP1 traffic
     * EP2 works with the same audio stream. EP4 is iso-only (DATA0, no
     * toggle) so AUTO_TOG — which only EP1-3 have — is not needed.
     *
     * EP3 is receive-only and EP4/EP2 transmit-only, so no endpoint is
     * bidirectional and the "+64" transmit offset that a bidirectional
     * endpoint needs never comes into play. */
    USBFSD->UEP4_1_MOD = USBFS_UEP4_TX_EN;
    USBFSD->UEP2_3_MOD = USBFS_UEP2_TX_EN | USBFS_UEP3_RX_EN;

    USBFSD->UEP0_DMA = (uint32_t)USBFS_EP0_Buf;
    USBFSD->UEP4_DMA = (uint32_t)USBFS_EP4_Buf;
    USBFSD->UEP2_DMA = (uint32_t)USBFS_EP2_Buf;
    USBFSD->UEP3_DMA = (uint32_t)USBFS_EP3_Buf;

    USBFSD->UEP0_RX_CTRL = USBFS_UEP_R_RES_ACK;
    /* EP3 stays deaf until the host selects alt setting 1 on the streaming
     * interface; j1_sink_set_alt() arms it. */
    USBFSD->UEP3_RX_CTRL = USBFS_UEP_R_RES_NAK;

    USBFSD->UEP4_TX_LEN = 0;
    USBFSD->UEP2_TX_LEN = 0;

    USBFSD->UEP0_TX_CTRL = USBFS_UEP_T_RES_NAK;
    USBFSD->UEP4_TX_CTRL = USBFS_UEP_T_RES_NAK;
    /* EP2 (HID media keys) init uses AUTO_TOG so the SIE owns the data-pid
     * sequence, and idles at plain NAK — the encoding every reference stack
     * (stock EVT, TinyUSB idle, ch32fun fsusb, WCH wch-usb-driver) uses on a
     * data endpoint. hidfix5 drops the earlier NYET (0x01) idle: RES 01 on an
     * IN endpoint is undocumented on this SIE, and we were the only stack
     * that ever sat there. */
    USBFSD->UEP2_TX_CTRL = USBFS_UEP_T_AUTO_TOG | USBFS_UEP_T_RES_NAK;

    /* Clear End-points Busy Status */
    for( uint8_t i = 0; i < DEF_UEP_NUM; i++ )
    {
        USBFS_Endp_Busy[ i ] = 0;
    }
}

/*********************************************************************
 * @fn      USBFS_Device_Init
 *
 * @brief   Initializes USB device.
 *
 * @return  none
 */
void USBFS_Device_Init( FunctionalState sta )
{
    if( sta )
    {
        USBFSH->BASE_CTRL = USBFS_UC_RESET_SIE | USBFS_UC_CLR_ALL;
        Delay_Us( 10 );
        USBFSH->BASE_CTRL = 0x00;
        USBFSD->INT_EN = USBFS_UIE_SUSPEND | USBFS_UIE_BUS_RST | USBFS_UIE_TRANSFER;
        USBFSD->BASE_CTRL = USBFS_UC_DEV_PU_EN | USBFS_UC_INT_BUSY | USBFS_UC_DMA_EN;
        USBFS_Device_Endp_Init( );
        USBFSD->UDEV_CTRL = USBFS_UD_PD_DIS | USBFS_UD_PORT_EN;
        NVIC_EnableIRQ( USBFS_IRQn );
    }
    else
    {
        USBFSH->BASE_CTRL = USBFS_UC_RESET_SIE | USBFS_UC_CLR_ALL;
        Delay_Us( 10 );
        USBFSD->BASE_CTRL = 0x00;
        NVIC_DisableIRQ( USBFS_IRQn );
    }
}

/*********************************************************************
 * @fn      USBFS_Endp_DataUp
 *
 * @brief   USBFS device data upload
 *
 * @return  none
 */
uint8_t USBFS_Endp_DataUp(uint8_t endp, uint8_t *pbuf, uint16_t len, uint8_t mod)
{
    uint8_t endp_mode;
    uint8_t buf_load_offset;

    /* DMA config, endp_ctrl config, endp_len config */
    if( (endp>=DEF_UEP1) && (endp<=DEF_UEP7) )
    {
        if( USBFS_Endp_Busy[ endp ] == 0 )
        {
            if( (endp == DEF_UEP1) || (endp == DEF_UEP4) )
            {
                /* endp1/endp4 */
                endp_mode = USBFSD_UEP_MOD(0);
                if( endp == DEF_UEP1 )
                {
                    endp_mode = (uint8_t)(endp_mode>>4);
                }
            }
            else if( (endp == DEF_UEP2) || (endp == DEF_UEP3) )
            {
                /* endp2/endp3 */
                endp_mode = USBFSD_UEP_MOD(1);
                if( endp == DEF_UEP3 )
                {
                    endp_mode = (uint8_t)(endp_mode>>4);
                }
            }
            else if( (endp == DEF_UEP5) || (endp == DEF_UEP6) )
            {
                /* endp5/endp6 */
                endp_mode = USBFSD_UEP_MOD(2);
                if( endp == DEF_UEP6 )
                {
                    endp_mode = (uint8_t)(endp_mode>>4);
                }
            }
            else
            {
                /* endp7 */
                endp_mode = USBFSD_UEP_MOD(3);
            }

            if( endp_mode & USBFSD_UEP_TX_EN )
            {
                if( endp_mode & USBFSD_UEP_RX_EN )
                {
                    buf_load_offset = 64;
                }
                else
                {
                    buf_load_offset = 0;
                }

                if( buf_load_offset == 0 )
                {
                    if( mod == DEF_UEP_DMA_LOAD )
                    {
                        /* DMA mode */
                        USBFSD_UEP_DMA(endp) = (uint16_t)(uint32_t)pbuf;
                    }
                    else
                    {
                        /* copy mode */
                        memcpy( USBFSD_UEP_BUF(endp), pbuf, len );
                    }
                }
                else
                {
                    memcpy( USBFSD_UEP_BUF(endp)+buf_load_offset, pbuf, len );
                }
                /* Set end-point busy */
                USBFS_Endp_Busy[ endp ] = 0x01;
                /* tx length */
                USBFSD_UEP_TLEN(endp) = len;
                /* response ack */
                USBFSD_UEP_CTRL(endp) = (USBFSD_UEP_CTRL(endp) & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_ACK;
            }
        }
        else
        {
            return 1;
        }
    }
    else
    {
        return 1;
    }
    return 0;
}


/*********************************************************************
 * @fn      USBFS_IRQHandler
 *
 * @brief   This function handles HD-FS exception.
 *
 * @return  none
 */
void USBFS_IRQHandler( void )
{
    uint8_t  intflag, intst, errflag;
    uint16_t len;
    uint16_t rxlen;
    uint8_t  early_clear = 0;

    intflag = USBFSD->INT_FG;
    intst   = USBFSD->INT_ST;
    /* Latch RX_LEN before anything else: it is a single register shared by
     * every endpoint, and the EP4 IN completion (~12 us after the EP3 OUT
     * data ends) overwrites it. Reading it later (as the EP3 branch used to)
     * returned the post-IN value 1022 and the packet was dropped. */
    rxlen   = (uint16_t)USBFSD->RX_LEN;

#if FB_LOG
    /* Diagnostic snapshots of the shared SIE status registers at ISR entry
     * (see uac2_sink.c evt_begin). */
    j1_isr_intflag = intflag;
    j1_isr_intst   = intst;
    j1_isr_rxlen   = rxlen;
    j1_isr_hist[(uint8_t)( j1_isr_hist_w & 7u )] = intst;
    j1_isr_hist_w  = (uint8_t)( j1_isr_hist_w + 1u );
#endif

    j1_isr_in++;
    if( intflag & USBFS_UIF_TRANSFER )
    {
        if( ( uint8_t )( intst & USBFS_UIS_ENDP_MASK ) == DEF_UEP3 ) j1_ep3_tok++;
#if FB_LOG
        {
            uint8_t ep = (uint8_t)( intst & USBFS_UIS_ENDP_MASK );
            uint8_t tk = (uint8_t)( intst & USBFS_UIS_TOKEN_MASK );
            if( tk == USBFS_UIS_TOKEN_IN && ep == DEF_UEP4 ) j1_ep4_tok++;
            else if( tk == USBFS_UIS_TOKEN_IN && ep == DEF_UEP2 ) j1_ep2_tok++;
            else if( tk == USBFS_UIS_TOKEN_SETUP ) j1_setup_cnt++;
            else if( ep == DEF_UEP0 ) j1_ep0_cnt++;
            else if( !( tk == USBFS_UIS_TOKEN_OUT && ep == DEF_UEP3 ) ) j1_other_tok++;
        }
#endif
    }

    if( intflag & USBFS_UIF_TRANSFER )
    {
        /* UC_INT_BUSY (set in USBFS_Device_Init) makes the SIE turn away every
         * IN token for as long as UIF_TRANSFER is pending. WCH's stack clears
         * the flag after processing. That is fine for control traffic but not
         * here: each 1 ms frame carries both the audio OUT on EP3 and the
         * feedback IN on EP1, and an IN token that lands while the OUT's
         * interrupt is still being serviced would lose that frame's feedback.
         * So clear first for the streaming endpoints. EP0 keeps the original
         * order: its handler reads the SETUP packet out of the same buffer a
         * new SETUP would overwrite. */
        if( ( intst & USBFS_UIS_ENDP_MASK ) != DEF_UEP0 )
        {
            USBFSD->INT_FG = USBFS_UIF_TRANSFER;
            early_clear = 1;
        }

        switch( intst & USBFS_UIS_TOKEN_MASK )
        {
            /* data-in stage processing */
            case USBFS_UIS_TOKEN_IN:
                switch( intst & ( USBFS_UIS_TOKEN_MASK | USBFS_UIS_ENDP_MASK ) )
                {
                    /* end-point 0 data in interrupt */
                    case USBFS_UIS_TOKEN_IN | DEF_UEP0:
                        if( USBFS_SetupReqLen == 0 )
                        {
                            /* all data sent: accept the status stage */
                            USBFSD->UEP0_RX_CTRL = USBFS_UEP_R_TOG|USBFS_UEP_R_RES_ACK;
                        }
                        /* the status stage went out: release the erratum hold */
                        if( usbfs_hold_ep4 || usbfs_hold_ep2 )
                        {
                            usbfs_hold_ep4 = 0u;
                            usbfs_hold_ep2 = 0u;
                            j1_sink_feedback_done();       /* re-arms the feedback packet */
                            USBFSD->UEP2_TX_CTRL = (uint8_t)( ( USBFSD->UEP2_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) |
                                                 ( USBFS_Endp_Busy[ DEF_UEP2 ] ? USBFS_UEP_T_RES_ACK
                                                                               : ( USBFS_UEP_T_AUTO_TOG | USBFS_UEP_T_RES_NAK ) ) );
                        }
                        if( ( USBFS_SetupReqType & USB_REQ_TYP_MASK ) != USB_REQ_TYP_STANDARD )
                        {
                            /* Non-standard request endpoint 0 Data upload: a class
                             * answer longer than one packet. None exists today
                             * (the longest is the 14-byte frequency range), but the
                             * path is here so adding one cannot truncate it. */
                            if( USBFS_SetupReqLen )
                            {
                                len = (USBFS_SetupReqLen >= DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : USBFS_SetupReqLen;
                                memcpy( USBFS_EP0_Buf, pUSBFS_Descr, len );
                                USBFS_SetupReqLen -= len;
                                pUSBFS_Descr += len;
                                USBFSD->UEP0_TX_LEN   = len;
                                USBFSD->UEP0_TX_CTRL ^= USBFS_UEP_T_TOG;
                            }
                        }
                        else
                        {
                            /* Standard request endpoint 0 Data upload */
                            switch( USBFS_SetupReqCode )
                            {
                                case USB_GET_DESCRIPTOR:
                                        len = (USBFS_SetupReqLen >= DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : USBFS_SetupReqLen;
                                        memcpy( USBFS_EP0_Buf, pUSBFS_Descr, len );
                                        USBFS_SetupReqLen -= len;
                                        pUSBFS_Descr += len;
                                        USBFSD->UEP0_TX_LEN   = len;
                                        USBFSD->UEP0_TX_CTRL ^= USBFS_UEP_T_TOG;
                                        break;

                                /* the address only takes effect once the status
                                 * stage of SET_ADDRESS has been acknowledged */
                                case USB_SET_ADDRESS:
                                        USBFSD->DEV_ADDR = (USBFSD->DEV_ADDR & USBFS_UDA_GP_BIT) | USBFS_DevAddr;
                                        break;

                                default:
                                        break;
                            }
                        }
                        break;

                    /* end-point 4 data in interrupt: a feedback packet went out.
                     * Isochronous, so no data toggle; just re-arm. */
                    case USBFS_UIS_TOKEN_IN | DEF_UEP4:
                        j1_sink_feedback_done();
                        break;

                    /* end-point 2 data in interrupt: a HID report went out.
                     * Toggle is hardware-managed (AUTO_TOG). TinyUSB's WCH
                     * driver validates TOG_OK on every non-isochronous
                     * completion and ignores mismatched ones — the SIE's
                     * toggle reporting has known quirks. */
                    case USBFS_UIS_TOKEN_IN | DEF_UEP2:
                        if( !( intst & USBFS_UIS_TOG_OK ) ) break;
                        USBFSD->UEP2_TX_CTRL = (USBFSD->UEP2_TX_CTRL & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_NAK;
                        USBFS_Endp_Busy[ DEF_UEP2 ] = 0;
                        j1_hid_done++;
                        j1_sink_hid_sent();   /* re-arm the feedback hid_send() paused */
                        break;

                    default :
                        break;
                }
                break;

            /* data-out stage processing */
            case USBFS_UIS_TOKEN_OUT:
                switch( intst & ( USBFS_UIS_TOKEN_MASK | USBFS_UIS_ENDP_MASK ) )
                {
                    /* end-point 0 data out interrupt */
                    case USBFS_UIS_TOKEN_OUT | DEF_UEP0:
                        len = (uint16_t)USBFSD->RX_LEN;
                        if( intst & USBFS_UIS_TOG_OK )
                        {
                            /* Only a host-to-device class request has an OUT
                             * data stage. A zero-length OUT with nothing left to
                             * send is the status stage of an IN transfer and
                             * carries no payload to deliver. */
                            if( ( USBFS_SetupReqType & USB_REQ_TYP_MASK ) != USB_REQ_TYP_STANDARD )
                            {
                                if( USBFS_SetupReqLen )
                                {
                                    j1_sink_class_data_out( USBFS_EP0_Buf, len );
                                    USBFS_SetupReqLen = 0;
                                }
                            }
                            if( USBFS_SetupReqLen == 0 )
                            {
                                /* status stage */
                                USBFSD->UEP0_TX_LEN  = 0;
                                USBFSD->UEP0_TX_CTRL = USBFS_UEP_T_TOG|USBFS_UEP_T_RES_ACK;
                            }
                        }
                        break;

                    /* end-point 3 data out interrupt: one frame of audio */
                    case USBFS_UIS_TOKEN_OUT | DEF_UEP3:
                        /* No TOG_OK test: isochronous packets are DATA0-only.
                         * rxlen was latched at ISR entry (see top of ISR). */
                        j1_sink_iso_out( USBFS_EP3_Buf, rxlen );
                        /* An isochronous OUT has no handshake, so "NONE" is the
                         * response that accepts data. */
                        USBFSD->UEP3_RX_CTRL = (uint8_t)( ( USBFSD->UEP3_RX_CTRL & ~USBFS_UEP_R_RES_MASK ) |
                                                   ( j1_sink_streaming() ? USBFS_UEP_R_RES_NONE : USBFS_UEP_R_RES_NAK ) );
                        break;

                    default:
                        break;
                }
                break;

            /* Setup stage processing */
            case USBFS_UIS_TOKEN_SETUP:
                USBFSD->UEP0_TX_CTRL = USBFS_UEP_T_TOG|USBFS_UEP_T_RES_NAK;
                USBFSD->UEP0_RX_CTRL = USBFS_UEP_R_TOG|USBFS_UEP_R_RES_NAK;
                /* Store All Setup Values */
                USBFS_SetupReqType  = pUSBFS_SetupReqPak->bRequestType;
                USBFS_SetupReqCode  = pUSBFS_SetupReqPak->bRequest;
                USBFS_SetupReqLen   = pUSBFS_SetupReqPak->wLength;
                USBFS_SetupReqValue = pUSBFS_SetupReqPak->wValue;
                USBFS_SetupReqIndex = pUSBFS_SetupReqPak->wIndex;
#if FB_LOG
                j1_sink_log_setup();
#endif
                len = 0;
                errflag = 0;
                /* CH32V20x erratum hold (TinyUSB #4246): a host-to-device
                 * SETUP opens the window — any IN completion on another
                 * endpoint before this transfer's status stage would be
                 * misread by the SIE as the status stage. Park the non-iso
                 * IN endpoints at NAK now: INT_BUSY is still active (EP0's
                 * UIF_TRANSFER is not cleared until the end of this ISR),
                 * so no token can slip in before the holds are written.
                 * Released at the status stage / stall / bus reset. */
                if( ( USBFS_SetupReqType & 0x80u ) == 0u )
                {
                    if( ( USBFSD->UEP4_TX_CTRL & USBFS_UEP_T_RES_MASK ) != USBFS_UEP_T_RES_NAK )
                    {
                        USBFSD->UEP4_TX_CTRL = ( USBFSD->UEP4_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) | USBFS_UEP_T_RES_NAK;
                        usbfs_hold_ep4 = 1u;
                    }
                    if( ( USBFSD->UEP2_TX_CTRL & USBFS_UEP_T_RES_MASK ) != USBFS_UEP_T_RES_NAK )
                    {
                        USBFSD->UEP2_TX_CTRL = ( USBFSD->UEP2_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) | USBFS_UEP_T_RES_NAK;
                        usbfs_hold_ep2 = 1u;
                    }
                }
                if( ( USBFS_SetupReqType & USB_REQ_TYP_MASK ) != USB_REQ_TYP_STANDARD )
                {
                    /* usb non-standard request processing: the class layer owns
                     * these. It hands back a response for device-to-host
                     * requests and merely accepts host-to-device ones. */
                    const uint8_t *resp = NULL;
                    uint16_t resp_len = 0;
                    bool handled = false;

                    if( USBFS_SetupReqType & USB_REQ_TYP_CLASS )
                    {
                        handled = j1_sink_setup( USBFS_SetupReqType, USBFS_SetupReqCode,
                                                 USBFS_SetupReqValue, USBFS_SetupReqIndex,
                                                 USBFS_SetupReqLen, &resp, &resp_len );
                    }
                    if( !handled )
                    {
                        errflag = 0xFF;
                    }
                    else if( USBFS_SetupReqType & DEF_UEP_IN )
                    {
                        /* Never send more than the answer holds, whatever the
                         * host asked for: WCH's CDC path skipped this clamp and
                         * would have read past its 7 bytes on a large wLength. */
                        if( USBFS_SetupReqLen > resp_len )
                        {
                            USBFS_SetupReqLen = resp_len;
                        }
                        len = (USBFS_SetupReqLen >= DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : USBFS_SetupReqLen;
                        memcpy( USBFS_EP0_Buf, resp, len );
                        pUSBFS_Descr = resp + len;
                    }
                }
                else
                {
                    /* usb standard request processing */
                    switch( USBFS_SetupReqCode )
                    {
                        /* get device/configuration/string/report/... descriptors */
                        case USB_GET_DESCRIPTOR:
                        {
                            const uint8_t type = (uint8_t)( USBFS_SetupReqValue >> 8 );

                            j1_sink_note_descriptor( type );
                            switch( type )
                            {
                                /* get usb device descriptor */
                                case USB_DESCR_TYP_DEVICE:
                                    pUSBFS_Descr = MyDevDescr;
                                    len = DEF_USBD_DEVICE_DESC_LEN;
                                    break;

                                /* get usb configuration descriptor. Which one
                                 * depends on the host (feedback format), so ask. */
                                case USB_DESCR_TYP_CONFIG:
                                    pUSBFS_Descr = j1_sink_config_descriptor();
                                    len = DEF_USBD_CONFIG_DESC_LEN;
                                    break;

                                /* BOS: bcdUSB is 2.01, so USB 2.0-era hosts ask
                                 * for it. Without it they log an error. */
                                case USB_DESCR_TYP_BOS:
                                    pUSBFS_Descr = MyBOSDescr;
                                    len = DEF_USBD_BOS_DESC_LEN;
                                    break;

                                /* HID report descriptor. A STANDARD
                                 * GET_DESCRIPTOR, not a class request, so it
                                 * lands here rather than in j1_sink_setup().
                                 * Its absence was the `usbhid: can't add hid
                                 * device: -32` in dmesg: the request STALLed,
                                 * and the kernel gave up on the interface. */
                                case USB_DESCR_TYP_REPORT:
                                    pUSBFS_Descr = MyHidReportDescr;
                                    len = DEF_USBD_HID_REPORT_DESC_LEN;
                                    break;

                                /* get usb string descriptor */
                                case USB_DESCR_TYP_STRING:
                                    switch( (uint8_t)( USBFS_SetupReqValue & 0xFF ) )
                                    {
                                        case DEF_STRING_DESC_LANG:
                                            pUSBFS_Descr = MyLangDescr;
                                            len = DEF_USBD_LANG_DESC_LEN;
                                            break;

                                        case DEF_STRING_DESC_MANU:
                                            pUSBFS_Descr = MyManuInfo;
                                            len = DEF_USBD_MANU_DESC_LEN;
                                            break;

                                        case DEF_STRING_DESC_PROD:
                                            pUSBFS_Descr = MyProdInfo;
                                            len = DEF_USBD_PROD_DESC_LEN;
                                            break;

                                        /* built at init from the chip's unique ID */
                                        case DEF_STRING_DESC_SERN:
                                            pUSBFS_Descr = j1_sink_serial_descriptor();
                                            len = pUSBFS_Descr[0];
                                            break;

                                        case DEF_STRING_DESC_AUDIO:
                                            pUSBFS_Descr = MyAudioItfInfo;
                                            len = DEF_USBD_AUDIO_ITF_DESC_LEN;
                                            break;

                                        case DEF_STRING_DESC_HID:
                                            pUSBFS_Descr = MyHidItfInfo;
                                            len = DEF_USBD_HID_ITF_DESC_LEN;
                                            break;

                                        default:
                                            errflag = 0xFF;
                                            break;
                                    }
                                    break;

                                default :
                                    errflag = 0xFF;
                                    break;
                            }

                            if( errflag == 0 )
                            {
                                /* Copy the first packet of the descriptor to the
                                 * EP0 buffer; the rest follows from the IN handler. */
                                if( USBFS_SetupReqLen > len )
                                {
                                    USBFS_SetupReqLen = len;
                                }
                                len = (USBFS_SetupReqLen >= DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : USBFS_SetupReqLen;
                                memcpy( USBFS_EP0_Buf, pUSBFS_Descr, len );
                                pUSBFS_Descr += len;
                            }
                            break;
                        }

                        /* set usb address */
                        case USB_SET_ADDRESS:
                            USBFS_DevAddr = (uint8_t)( USBFS_SetupReqValue & 0xFF );
                            break;

                        /* Get usb configuration now set */
                        case USB_GET_CONFIGURATION:
                            USBFS_EP0_Buf[0] = USBFS_DevConfig;
                            if( USBFS_SetupReqLen > 1 )
                            {
                                USBFS_SetupReqLen = 1;
                            }
                            break;

                        /* Set usb configuration to use */
                        case USB_SET_CONFIGURATION:
                            USBFS_DevConfig = (uint8_t)( USBFS_SetupReqValue & 0xFF );
                            if( USBFS_DevConfig == 1 )
                            {
                                USBFS_DevEnumStatus = 0x01;
                            }
                            else if( USBFS_DevConfig == 0 )
                            {
                                /* back to the addressed state: every endpoint
                                 * goes idle and the stream, if any, is over */
                                USBFS_DevEnumStatus = 0;
                                USBFS_Device_Endp_Init( );
                                j1_sink_bus_reset( );
                            }
                            else
                            {
                                errflag = 0xFF;      /* one configuration only */
                            }
                            break;

                        /* Clear or disable one usb feature */
                        case USB_CLEAR_FEATURE:
                            if( ( USBFS_SetupReqType & USB_REQ_RECIP_MASK ) == USB_REQ_RECIP_DEVICE )
                            {
                                /* clear one device feature */
                                if( (uint8_t)( USBFS_SetupReqValue & 0xFF ) == USB_REQ_FEAT_REMOTE_WAKEUP )
                                {
                                    USBFS_DevSleepStatus &= ~0x01;
                                }
                                else
                                {
                                    errflag = 0xFF;
                                }
                            }
                            else if( ( USBFS_SetupReqType & USB_REQ_RECIP_MASK ) == USB_REQ_RECIP_ENDP )
                            {
                                /* Clear End-point Feature */
                                if( (uint8_t)( USBFS_SetupReqValue & 0xFF ) == USB_REQ_FEAT_ENDP_HALT )
                                {
                                    switch( (uint8_t)( USBFS_SetupReqIndex & 0xFF ) )
                                    {
                                        case ( DEF_UEP_IN | DEF_UEP4 ):
                                            /* isochronous: cannot actually be halted */
                                            break;

                                        case ( DEF_UEP_IN | DEF_UEP2 ):
                                            /* Clearing HALT resets the toggle to DATA0 (spec) — clear the
                                             * TOG bit but keep AUTO_TOG so the SIE keeps owning the
                                             * sequence. A full-register assignment here is what desynced
                                             * the toggle against phones (bench 36/36 passed only because
                                             * the Pi never clear-halts an interrupt endpoint). */
                                            USBFSD->UEP2_TX_CTRL = ( USBFSD->UEP2_TX_CTRL & ~( USBFS_UEP_T_RES_MASK | USBFS_UEP_T_TOG ) ) | USBFS_UEP_T_RES_NAK;
                                            USBFS_Endp_Busy[ DEF_UEP2 ] = 0;
                                            break;

                                        case ( DEF_UEP_OUT | DEF_UEP3 ):
                                            /* isochronous: cannot actually be halted */
                                            break;

                                        default:
                                            errflag = 0xFF;
                                            break;
                                    }
                                }
                                else
                                {
                                    errflag = 0xFF;
                                }
                            }
                            else
                            {
                                errflag = 0xFF;
                            }
                            break;

                        /* set or enable one usb feature */
                        case USB_SET_FEATURE:
                            if( ( USBFS_SetupReqType & USB_REQ_RECIP_MASK ) == USB_REQ_RECIP_DEVICE )
                            {
                                /* Set Device Feature */
                                if( (uint8_t)( USBFS_SetupReqValue & 0xFF ) == USB_REQ_FEAT_REMOTE_WAKEUP )
                                {
                                    if( MyCfgDescr[ 7 ] & 0x20 )
                                    {
                                        /* Set Wake-up flag, device prepare to sleep */
                                        USBFS_DevSleepStatus |= 0x01;
                                    }
                                    else
                                    {
                                        errflag = 0xFF;
                                    }
                                }
                                else
                                {
                                    errflag = 0xFF;
                                }
                            }
                            else if( ( USBFS_SetupReqType & USB_REQ_RECIP_MASK ) == USB_REQ_RECIP_ENDP )
                            {
                                /* Set End-point Feature */
                                if( (uint8_t)( USBFS_SetupReqValue & 0xFF ) == USB_REQ_FEAT_ENDP_HALT )
                                {
                                    /* Set end-points status stall */
                                    switch( (uint8_t)( USBFS_SetupReqIndex & 0xFF ) )
                                    {
                                        case ( DEF_UEP_IN | DEF_UEP4 ):
                                            USBFSD->UEP4_TX_CTRL = ( USBFSD->UEP4_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) | USBFS_UEP_T_RES_STALL;
                                            break;

                                        case ( DEF_UEP_IN | DEF_UEP2 ):
                                            USBFSD->UEP2_TX_CTRL = ( USBFSD->UEP2_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) | USBFS_UEP_T_RES_STALL;
                                            break;

                                        case ( DEF_UEP_OUT | DEF_UEP3 ):
                                            USBFSD->UEP3_RX_CTRL = ( USBFSD->UEP3_RX_CTRL & ~USBFS_UEP_R_RES_MASK ) | USBFS_UEP_R_RES_STALL;
                                            break;

                                        default:
                                            errflag = 0xFF;
                                            break;
                                    }
                                }
                                else
                                {
                                    errflag = 0xFF;
                                }
                            }
                            else
                            {
                                errflag = 0xFF;
                            }
                            break;

                        /* This request allows the host to select another setting for the specified interface  */
                        case USB_GET_INTERFACE:
                            if( (uint8_t)( USBFS_SetupReqIndex & 0xFF ) >= ITF_NUM_TOTAL )
                            {
                                errflag = 0xFF;
                            }
                            else
                            {
                                USBFS_EP0_Buf[0] = j1_sink_get_alt( (uint8_t)( USBFS_SetupReqIndex & 0xFF ) );
                                if( USBFS_SetupReqLen > 1 )
                                {
                                    USBFS_SetupReqLen = 1;
                                }
                            }
                            break;

                        /* Alt 1 on the streaming interface is the host opening
                         * the audio; alt 0 closes it. */
                        case USB_SET_INTERFACE:
                            if( !j1_sink_set_alt( (uint8_t)( USBFS_SetupReqIndex & 0xFF ),
                                                  (uint8_t)( USBFS_SetupReqValue & 0xFF ) ) )
                            {
                                errflag = 0xFF;
                            }
                            break;

                        /* host get status of specified device/interface/end-points */
                        case USB_GET_STATUS:
                            USBFS_EP0_Buf[ 0 ] = 0x00;
                            USBFS_EP0_Buf[ 1 ] = 0x00;
                            if( ( USBFS_SetupReqType & USB_REQ_RECIP_MASK ) == USB_REQ_RECIP_DEVICE )
                            {
                                if( USBFS_DevSleepStatus & 0x01 )
                                {
                                    USBFS_EP0_Buf[ 0 ] = 0x02;
                                }
                            }
                            else if( ( USBFS_SetupReqType & USB_REQ_RECIP_MASK ) == USB_REQ_RECIP_INTERF )
                            {
                                if( (uint8_t)( USBFS_SetupReqIndex & 0xFF ) >= ITF_NUM_TOTAL )
                                {
                                    errflag = 0xFF;
                                }
                            }
                            else if( ( USBFS_SetupReqType & USB_REQ_RECIP_MASK ) == USB_REQ_RECIP_ENDP )
                            {
                                switch( (uint8_t)( USBFS_SetupReqIndex & 0xFF ) )
                                {
                                    case ( DEF_UEP_IN | DEF_UEP4 ):
                                        if( ( USBFSD->UEP4_TX_CTRL & USBFS_UEP_T_RES_MASK ) == USBFS_UEP_T_RES_STALL )
                                        {
                                            USBFS_EP0_Buf[ 0 ] = 0x01;
                                        }
                                        break;

                                    case ( DEF_UEP_IN | DEF_UEP2 ):
                                        if( ( USBFSD->UEP2_TX_CTRL & USBFS_UEP_T_RES_MASK ) == USBFS_UEP_T_RES_STALL )
                                        {
                                            USBFS_EP0_Buf[ 0 ] = 0x01;
                                        }
                                        break;

                                    case ( DEF_UEP_OUT | DEF_UEP3 ):
                                        if( ( USBFSD->UEP3_RX_CTRL & USBFS_UEP_R_RES_MASK ) == USBFS_UEP_R_RES_STALL )
                                        {
                                            USBFS_EP0_Buf[ 0 ] = 0x01;
                                        }
                                        break;

                                    default:
                                        errflag = 0xFF;
                                        break;
                                }
                            }
                            else
                            {
                                errflag = 0xFF;
                            }

                            if( USBFS_SetupReqLen > 2 )
                            {
                                USBFS_SetupReqLen = 2;
                            }
                            break;

                        default:
                            errflag = 0xFF;
                            break;
                    }
                }
                /* errflag = 0xFF means a request not support or some errors occurred, else correct */
                if( errflag == 0xff)
                {
                    /* if one request not support, return stall */
                    USBFSD->UEP0_TX_CTRL = USBFS_UEP_T_TOG|USBFS_UEP_T_RES_STALL;
                    USBFSD->UEP0_RX_CTRL = USBFS_UEP_R_TOG|USBFS_UEP_R_RES_STALL;
                }
                else
                {
                    /* end-point 0 data Tx/Rx */
                    if( USBFS_SetupReqType & DEF_UEP_IN )
                    {
                        /* tx */
                        len = (USBFS_SetupReqLen>DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : USBFS_SetupReqLen;
                        USBFS_SetupReqLen -= len;
                        USBFSD->UEP0_TX_LEN  = len;
                        USBFSD->UEP0_TX_CTRL = USBFS_UEP_T_TOG|USBFS_UEP_T_RES_ACK;
                    }
                    else
                    {
                        /* rx */
                        if( USBFS_SetupReqLen == 0 )
                        {
                            USBFSD->UEP0_TX_LEN  = 0;
                            USBFSD->UEP0_TX_CTRL = USBFS_UEP_T_TOG|USBFS_UEP_T_RES_ACK;
                        }
                        else
                        {
                            USBFSD->UEP0_RX_CTRL = USBFS_UEP_R_TOG|USBFS_UEP_R_RES_ACK;
                        }
                    }
                }
                break;

            default :
                break;
        }
        if( !early_clear )
        {
            USBFSD->INT_FG = USBFS_UIF_TRANSFER;
        }
    }
    else if( intflag & USBFS_UIF_BUS_RST )
    {
        /* usb reset interrupt processing */
        USBFS_DevConfig = 0;
        USBFS_DevAddr = 0;
        USBFS_DevSleepStatus = 0;
        USBFS_DevEnumStatus = 0;
        usbfs_hold_ep4 = 0;
        usbfs_hold_ep2 = 0;

        USBFSD->DEV_ADDR = 0;
        USBFS_Device_Endp_Init( );
        j1_sink_bus_reset( );
        USBFSD->INT_FG = USBFS_UIF_BUS_RST;
    }
    else if( intflag & USBFS_UIF_SUSPEND )
    {
        USBFSD->INT_FG = USBFS_UIF_SUSPEND;
        Delay_Us(10);
        /* usb suspend interrupt processing */
        if( USBFSD->MIS_ST & USBFS_UMS_SUSPEND )
        {
            USBFS_DevSleepStatus |= 0x02;
            if( USBFS_DevSleepStatus == 0x03 )
            {
                /* Handling usb sleep here */
            }
        }
        else
        {
            USBFS_DevSleepStatus &= ~0x02;
        }
    }
    else
    {
        /* other interrupts */
        USBFSD->INT_FG = intflag;
    }
}

/*********************************************************************
 * @fn      USBFS_Send_Resume
 *
 * @brief   USBFS device sends wake-up signal to host
 *
 * @return  none
 */
void USBFS_Send_Resume(void)
{

}

