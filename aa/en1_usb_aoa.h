/* USB Android Open Accessory transport, see en1_usb_aoa.c. One phone at a time. */
#ifndef EN1_USB_AOA_H
#define EN1_USB_AOA_H

/* Finds a phone, switches it to accessory mode if needed and returns a stream socket for
 * aap_session_create(), or -1. run is looked at while waiting: *run == 0 stops at once. */
int en1_usb_aoa_open(volatile int *run);

/* 1 = the phone was already in accessory mode, so it may still be in an old session. */
int en1_usb_aoa_was_adopted(void);

/* reset = 1: USB reset, so that a phone that stopped answering starts anew. */
void en1_usb_aoa_close(int reset);

#endif
