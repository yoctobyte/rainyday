/* uac: USB sound cards of the USB Audio Class 1 (headsets, speakers,
   microphones, small USB sound cards) for the USB driver; each one an
   ALSA card (lib/alsa.c: /dev/snd/controlCN, pcmCND0p, pcmCND0c), its
   playback and capture isochronous, its feature units' volume and mute
   the mixer's (ticket 0089). */
#ifndef UAC_H
#define UAC_H

#include "../lib/usb.h"

#define UAC_MAX 4

int uac_preopen(void);                  /* (lib/alsa.c's alsa_preopen) */
/* a device enumerated: its audio function taken (1), or none (0) */
int uac_attach(struct usbdev *u);
void uac_detach(struct usbdev *u);
/* an endpoint delivered: captured samples of ours (1), or not (0) */
int uac_report(struct usbdev *u, int ep, const uint8_t *buf, int len);

#endif
