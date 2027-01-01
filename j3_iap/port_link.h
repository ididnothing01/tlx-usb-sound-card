/* port_link.h — car transport buttons -> phone media keys.
 *
 * Board B's level_link command channel, collapsed to a function call now that
 * both ends live on one chip: the iAP PlayControlCmd value is handed to the
 * J1 side (uac2_sink.c), which maps it to a HID consumer usage.
 */
#ifndef IAP_PORT_LINK_H
#define IAP_PORT_LINK_H

#include <stdint.h>

void level_link_send_command(uint8_t cmd);

#endif /* IAP_PORT_LINK_H */
