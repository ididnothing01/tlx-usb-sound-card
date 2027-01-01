/* port_link.c — car transport buttons -> phone media keys.
 *
 * On board B, level_link_send_command() forwarded the car's buttons to board A
 * over the strobe-framed UART link, and A turned them into HID consumer key
 * presses for the phone. On one chip the link is a function call: the iAP
 * PlayControlCmd value goes straight to the J1 side (uac2_sink.c), which owns
 * the mapping to a HID usage and the press/release timing. The value is
 * carried untranslated, exactly as it was on the wire between the boards.
 *
 * Called from tud_task() (the iAP frame arrives through tud_hid_set_report_cb),
 * i.e. main-loop context, which is where the HID key functions expect to run.
 */
#include "port_link.h"
#include "compat.h"
#include "uac2_sink.h"

void level_link_send_command(uint8_t cmd)
{
    static uint32_t dropped;

    /* No HID equivalent, a key already in flight, or the phone's bus is
     * suspended: dropped, not queued. A queued press that lands seconds later
     * is worse than none. */
    if( j1_sink_hid_playcontrol( cmd ) )
    {
        dropped = 0;
        return;
    }
    dropped++;
    LOG_DBG("port_link: cmd 0x%02x not forwarded, total=%lu", cmd, (unsigned long)dropped);
}
