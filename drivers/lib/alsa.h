/* alsa: a sound card as Linux's ALSA shows it, for a userland driver:
   /dev/snd/controlCN and pcmCND0p/c served through the kernel's
   /dev/dri-host (DRIHOST_KIND_SOUND; ticket 0089), so that alsa-lib and
   everything above it (aplay, PipeWire, PulseAudio) run unchanged.

   This is the glue every sound driver shares: the PCM's parameters (the
   kernel's refinement rules), its states, the ring buffer (a memfd the
   program maps or writes through WRITEI/READI), positions, poll, xruns,
   drain; and the mixer's elements (integer volumes with a dB range,
   switches). A backend (USB audio, HD Audio, virtio-snd...) only says what
   its streams can do and its controls, starts and stops a stream, and
   moves samples: alsa_pull for playback, alsa_push for capture, each as
   the hardware takes or gives them. hw_ptr is what it took or gave. */
#ifndef ALSA_H
#define ALSA_H

#include <poll.h>
#include <stdint.h>

#define ALSA_MAX 8                      /* cards in one process */
#define ALSA_MAX_CTL 16
#define ALSA_PLAY 0
#define ALSA_CAPT 1

struct alsa_caps {                      /* a stream's (none: formats 0) */
    uint64_t formats;                   /* 1ull << SNDRV_PCM_FORMAT_* */
    unsigned rates[16];                 /* the rates it takes */
    int nrates;
    unsigned ch_min, ch_max;
};

struct alsa_ctl {
    char name[44];                      /* "PCM Playback Volume" */
    int index;                          /* the same name's 0, 1, ... (alsa_card_new numbers them) */
    int type;                           /* SNDRV_CTL_ELEM_TYPE_BOOLEAN or _INTEGER */
    int count;                          /* values: 1, or one a channel */
    long min, max, step;
    int db;                             /* 1: db_min..db_max (1/100 dB) over min..max */
    int db_min, db_max;
};

struct alsa_ops {
    /* start stream st (ALSA_PLAY, ALSA_CAPT) at rate Hz, ch channels and
       format (SNDRV_PCM_FORMAT_*): 0, or -errno */
    int (*start)(void *drv, int st, unsigned rate, unsigned ch, int format);
    void (*stop)(void *drv, int st);
    /* control i's values (count of them) set: 0, or -errno */
    int (*set)(void *drv, int i, const long *v);
};

struct alsa_names {
    const char *id;                     /* "Device" (the card's short id) */
    const char *driver;                 /* "USB-Audio" (alsa-lib's cards/DRIVER.conf) */
    const char *name;                   /* the product */
    const char *longname;
    const char *mixer;                  /* "USB Mixer" */
    const char *components;             /* "USB0c45:184c" */
    int usbfd, usbif;                   /* the USB device's kernel file and its interface (/sys), or -1 */
};

struct alsa_card;

/* /dev/dri-host opened while that is still allowed (root, before
   confinement): each card's nodes are made through it later. -1 if not */
int alsa_preopen(void);
/* a card: its nodes made (the lowest free number); 0 if not. ctls'
   values start as vals (count each, one after another) */
struct alsa_card *alsa_card_new(const struct alsa_names *n, const struct alsa_caps *play, const struct alsa_caps *capt,
                                const struct alsa_ctl *ctls, int nctl, const long *vals, const struct alsa_ops *ops,
                                void *drv);
int alsa_card_num(struct alsa_card *c);
/* the device went: programs get ENODEV, the nodes go */
void alsa_card_free(struct alsa_card *c);

/* the hardware takes n frames of playback: written to buf (silence where
   the program has none) */
void alsa_pull(struct alsa_card *c, void *buf, unsigned n);
/* the hardware gave n frames of capture */
void alsa_push(struct alsa_card *c, const void *buf, unsigned n);
/* frames the hardware holds past hw_ptr (playback: taken, not yet heard) */
void alsa_set_delay(struct alsa_card *c, int st, unsigned frames);
/* a control changed on the device's side (a button) */
void alsa_ctl_changed(struct alsa_card *c, int i, const long *v);

/* the cards' server files, to wait on (POLLIN: programs' requests) */
int alsa_fds(struct pollfd *p, int max);
void alsa_serve(int fd);

/* bytes a sample of format takes (0: not one we know) */
int alsa_format_bytes(int format);

#endif
