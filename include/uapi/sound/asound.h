/* Rainyday uapi: <sound/asound.h>, ALSA's interface to sound cards
   (/dev/snd/controlCN and pcmCNDNp/c). On Rainyday a card is served by a
   process (drivers/lib/alsa.c, usbhid's USB Audio: drivers/usbhid/uac.c),
   which answers these ioctls for libasound, PipeWire and the rest, so the
   numbers and layouts must be Linux's exactly (facts of its ABI, see
   PROVENANCE.md); the words are ours. x86-64 (64-bit long, 64-bit time_t:
   the "64" and plain layouts are the same there). Only what Rainyday's
   cards implement is defined; what Linux has beyond it is named where it
   would go. Needs no <asm/byteorder.h>: little-endian only. */
#ifndef RAINYDAY_UAPI_SOUND_ASOUND_H
#define RAINYDAY_UAPI_SOUND_ASOUND_H

#include <linux/types.h>                /* __u32, __u64, __kernel_off_t, __kernel_pid_t */
#include <sys/ioctl.h>                  /* _IO, _IOR, _IOW, _IOWR */
#include <time.h>                       /* struct timespec */

#define SNDRV_PROTOCOL_VERSION(major, minor, subminor) (((major) << 16) | ((minor) << 8) | (subminor))
#define SNDRV_PROTOCOL_MAJOR(version) (((version) >> 16) & 0xffff)
#define SNDRV_PROTOCOL_MINOR(version) (((version) >> 8) & 0xff)
#define SNDRV_PROTOCOL_MICRO(version) ((version) & 0xff)

/* (not here: hwdep, rawmidi, timer, UMP, compress, sequencer interfaces) */

/* an S/PDIF channel's status and subcode, a control value's iec958 form */
struct snd_aes_iec958 {
    unsigned char status[24];
    unsigned char subcode[147];
    unsigned char pad;
    unsigned char dig_subframe[4];
};

/* ---- PCM: /dev/snd/pcmCNDNp (playback), ...c (capture) ---- */

#define SNDRV_PCM_VERSION SNDRV_PROTOCOL_VERSION(2, 0, 18)

typedef unsigned long snd_pcm_uframes_t;
typedef signed long snd_pcm_sframes_t;
/* (Linux marks these int typedefs __bitwise, a sparse annotation only) */
typedef int snd_pcm_access_t;
typedef int snd_pcm_format_t;
typedef int snd_pcm_subformat_t;
typedef int snd_pcm_state_t;

enum {                                  /* snd_pcm_info.dev_class */
    SNDRV_PCM_CLASS_GENERIC = 0,
    SNDRV_PCM_CLASS_MULTI,
    SNDRV_PCM_CLASS_MODEM,
    SNDRV_PCM_CLASS_DIGITIZER,
};

enum {
    SNDRV_PCM_STREAM_PLAYBACK = 0,
    SNDRV_PCM_STREAM_CAPTURE,
};

#define SNDRV_PCM_ACCESS_MMAP_INTERLEAVED    ((snd_pcm_access_t)0)
#define SNDRV_PCM_ACCESS_MMAP_NONINTERLEAVED ((snd_pcm_access_t)1)
#define SNDRV_PCM_ACCESS_MMAP_COMPLEX        ((snd_pcm_access_t)2)
#define SNDRV_PCM_ACCESS_RW_INTERLEAVED      ((snd_pcm_access_t)3)
#define SNDRV_PCM_ACCESS_RW_NONINTERLEAVED   ((snd_pcm_access_t)4)

/* sample formats: the ones a USB Audio card's samples come in (the other
   numbers, 3-5, 7-9, 11-13, 15-31, 33 and up, are Linux's and not here) */
#define SNDRV_PCM_FORMAT_S8       ((snd_pcm_format_t)0)
#define SNDRV_PCM_FORMAT_U8       ((snd_pcm_format_t)1)
#define SNDRV_PCM_FORMAT_S16_LE   ((snd_pcm_format_t)2)
#define SNDRV_PCM_FORMAT_S24_LE   ((snd_pcm_format_t)6)    /* in the low three bytes of four */
#define SNDRV_PCM_FORMAT_S32_LE   ((snd_pcm_format_t)10)
#define SNDRV_PCM_FORMAT_FLOAT_LE ((snd_pcm_format_t)14)
#define SNDRV_PCM_FORMAT_S24_3LE  ((snd_pcm_format_t)32)   /* three bytes */

#define SNDRV_PCM_SUBFORMAT_STD ((snd_pcm_subformat_t)0)

/* snd_pcm_hw_params.info */
#define SNDRV_PCM_INFO_MMAP           0x00000001
#define SNDRV_PCM_INFO_MMAP_VALID     0x00000002
#define SNDRV_PCM_INFO_DOUBLE         0x00000004
#define SNDRV_PCM_INFO_BATCH          0x00000010
#define SNDRV_PCM_INFO_INTERLEAVED    0x00000100
#define SNDRV_PCM_INFO_NONINTERLEAVED 0x00000200
#define SNDRV_PCM_INFO_BLOCK_TRANSFER 0x00010000
#define SNDRV_PCM_INFO_RESUME         0x00040000
#define SNDRV_PCM_INFO_PAUSE          0x00080000

#define SNDRV_PCM_STATE_OPEN         ((snd_pcm_state_t)0)
#define SNDRV_PCM_STATE_SETUP        ((snd_pcm_state_t)1)
#define SNDRV_PCM_STATE_PREPARED     ((snd_pcm_state_t)2)
#define SNDRV_PCM_STATE_RUNNING      ((snd_pcm_state_t)3)
#define SNDRV_PCM_STATE_XRUN         ((snd_pcm_state_t)4)
#define SNDRV_PCM_STATE_DRAINING     ((snd_pcm_state_t)5)
#define SNDRV_PCM_STATE_PAUSED       ((snd_pcm_state_t)6)
#define SNDRV_PCM_STATE_SUSPENDED    ((snd_pcm_state_t)7)
#define SNDRV_PCM_STATE_DISCONNECTED ((snd_pcm_state_t)8)

/* mmap offsets of a PCM device's pages: its data; its status and control
   (the 64-bit layouts, "NEW", are the plain ones on x86-64) */
enum {
    SNDRV_PCM_MMAP_OFFSET_DATA = 0x00000000,
    SNDRV_PCM_MMAP_OFFSET_STATUS_OLD = 0x80000000,
    SNDRV_PCM_MMAP_OFFSET_CONTROL_OLD = 0x81000000,
    SNDRV_PCM_MMAP_OFFSET_STATUS_NEW = 0x82000000,
    SNDRV_PCM_MMAP_OFFSET_CONTROL_NEW = 0x83000000,
    SNDRV_PCM_MMAP_OFFSET_STATUS = SNDRV_PCM_MMAP_OFFSET_STATUS_OLD,
    SNDRV_PCM_MMAP_OFFSET_CONTROL = SNDRV_PCM_MMAP_OFFSET_CONTROL_OLD,
};

struct snd_pcm_info {
    unsigned int device;
    unsigned int subdevice;
    int stream;                         /* SNDRV_PCM_STREAM_* */
    int card;
    unsigned char id[64];
    unsigned char name[80];
    unsigned char subname[32];
    int dev_class;                      /* SNDRV_PCM_CLASS_* */
    int dev_subclass;
    unsigned int subdevices_count;
    unsigned int subdevices_avail;
    unsigned char pad1[16];             /* (once the sync id) */
    unsigned char reserved[64];
};

/* hw_params: three masks (access, format, subformat), then intervals
   numbered 8..19 */
typedef int snd_pcm_hw_param_t;
#define SNDRV_PCM_HW_PARAM_ACCESS         0
#define SNDRV_PCM_HW_PARAM_FORMAT         1
#define SNDRV_PCM_HW_PARAM_SUBFORMAT      2
#define SNDRV_PCM_HW_PARAM_FIRST_MASK     SNDRV_PCM_HW_PARAM_ACCESS
#define SNDRV_PCM_HW_PARAM_LAST_MASK      SNDRV_PCM_HW_PARAM_SUBFORMAT
#define SNDRV_PCM_HW_PARAM_SAMPLE_BITS    8
#define SNDRV_PCM_HW_PARAM_FRAME_BITS     9
#define SNDRV_PCM_HW_PARAM_CHANNELS       10
#define SNDRV_PCM_HW_PARAM_RATE           11
#define SNDRV_PCM_HW_PARAM_PERIOD_TIME    12        /* us */
#define SNDRV_PCM_HW_PARAM_PERIOD_SIZE    13        /* frames */
#define SNDRV_PCM_HW_PARAM_PERIOD_BYTES   14
#define SNDRV_PCM_HW_PARAM_PERIODS        15
#define SNDRV_PCM_HW_PARAM_BUFFER_TIME    16        /* us */
#define SNDRV_PCM_HW_PARAM_BUFFER_SIZE    17        /* frames */
#define SNDRV_PCM_HW_PARAM_BUFFER_BYTES   18
#define SNDRV_PCM_HW_PARAM_TICK_TIME      19
#define SNDRV_PCM_HW_PARAM_FIRST_INTERVAL SNDRV_PCM_HW_PARAM_SAMPLE_BITS
#define SNDRV_PCM_HW_PARAM_LAST_INTERVAL  SNDRV_PCM_HW_PARAM_TICK_TIME

#define SNDRV_PCM_HW_PARAMS_NORESAMPLE       (1 << 0)
#define SNDRV_PCM_HW_PARAMS_EXPORT_BUFFER    (1 << 1)
#define SNDRV_PCM_HW_PARAMS_NO_PERIOD_WAKEUP (1 << 2)

struct snd_interval {
    unsigned int min, max;
    unsigned int openmin : 1, openmax : 1, integer : 1, empty : 1;
};

#define SNDRV_MASK_MAX 256

struct snd_mask {
    __u32 bits[(SNDRV_MASK_MAX + 31) / 32];
};

struct snd_pcm_hw_params {
    unsigned int flags;                 /* SNDRV_PCM_HW_PARAMS_* */
    struct snd_mask masks[SNDRV_PCM_HW_PARAM_LAST_MASK - SNDRV_PCM_HW_PARAM_FIRST_MASK + 1];
    struct snd_mask mres[5];            /* (reserved masks) */
    struct snd_interval intervals[SNDRV_PCM_HW_PARAM_LAST_INTERVAL - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL + 1];
    struct snd_interval ires[9];        /* (reserved intervals) */
    unsigned int rmask;                 /* asked to be refined */
    unsigned int cmask;                 /* changed by the refining */
    unsigned int info;                  /* SNDRV_PCM_INFO_* */
    unsigned int msbits;                /* significant bits of a sample */
    unsigned int rate_num, rate_den;
    snd_pcm_uframes_t fifo_size;
    unsigned char sync[16];             /* (once the sync id) */
    unsigned char reserved[48];
};

enum {
    SNDRV_PCM_TSTAMP_NONE = 0,
    SNDRV_PCM_TSTAMP_ENABLE,
    SNDRV_PCM_TSTAMP_LAST = SNDRV_PCM_TSTAMP_ENABLE,
};

struct snd_pcm_sw_params {
    int tstamp_mode;                    /* SNDRV_PCM_TSTAMP_* */
    unsigned int period_step;
    unsigned int sleep_min;
    snd_pcm_uframes_t avail_min;        /* wake up when this much is free (or filled) */
    snd_pcm_uframes_t xfer_align;       /* (no longer used) */
    snd_pcm_uframes_t start_threshold;  /* start by itself once this much is queued */
    snd_pcm_uframes_t stop_threshold;   /* stop (xrun) when this much is free */
    snd_pcm_uframes_t silence_threshold;
    snd_pcm_uframes_t silence_size;
    snd_pcm_uframes_t boundary;         /* where the pointers wrap */
    unsigned int proto;                 /* the client's SNDRV_PCM_VERSION */
    unsigned int tstamp_type;           /* SNDRV_PCM_TSTAMP_TYPE_* */
    unsigned char reserved[56];
};

struct snd_pcm_channel_info {
    unsigned int channel;
    __kernel_off_t offset;              /* where its samples are mapped */
    unsigned int first;                 /* its first sample, in bits */
    unsigned int step;                  /* between its samples, in bits */
};

struct snd_pcm_status {
    snd_pcm_state_t state;
    unsigned char pad1[sizeof(time_t) - sizeof(int)];
    struct timespec trigger_tstamp;     /* when it was started, stopped or paused */
    struct timespec tstamp;             /* of this status */
    snd_pcm_uframes_t appl_ptr;
    snd_pcm_uframes_t hw_ptr;
    snd_pcm_sframes_t delay;
    snd_pcm_uframes_t avail;
    snd_pcm_uframes_t avail_max;
    snd_pcm_uframes_t overrange;
    snd_pcm_state_t suspended_state;
    __u32 audio_tstamp_data;
    struct timespec audio_tstamp;
    struct timespec driver_tstamp;
    __u32 audio_tstamp_accuracy;
    unsigned char reserved[52 - 2 * sizeof(struct timespec)];
};

/* the status and control pages (mapped, or through SYNC_PTR) */
struct snd_pcm_mmap_status {
    snd_pcm_state_t state;
    int pad1;
    snd_pcm_uframes_t hw_ptr;
    struct timespec tstamp;
    snd_pcm_state_t suspended_state;
    struct timespec audio_tstamp;
};

struct snd_pcm_mmap_control {
    snd_pcm_uframes_t appl_ptr;
    snd_pcm_uframes_t avail_min;
};

#define SNDRV_PCM_SYNC_PTR_HWSYNC    (1 << 0)
#define SNDRV_PCM_SYNC_PTR_APPL      (1 << 1)   /* take appl_ptr from the server */
#define SNDRV_PCM_SYNC_PTR_AVAIL_MIN (1 << 2)   /* take avail_min from the server */

struct snd_pcm_sync_ptr {
    unsigned int flags;                 /* SNDRV_PCM_SYNC_PTR_* */
    union {
        struct snd_pcm_mmap_status status;
        unsigned char reserved[64];
    } s;
    union {
        struct snd_pcm_mmap_control control;
        unsigned char reserved[64];
    } c;
};

struct snd_xferi {                      /* READI/WRITEI: interleaved frames */
    snd_pcm_sframes_t result;
    void *buf;
    snd_pcm_uframes_t frames;
};

struct snd_xfern {                      /* READN/WRITEN: a buffer per channel */
    snd_pcm_sframes_t result;
    void **bufs;
    snd_pcm_uframes_t frames;
};

enum {
    SNDRV_PCM_TSTAMP_TYPE_GETTIMEOFDAY = 0,
    SNDRV_PCM_TSTAMP_TYPE_MONOTONIC,
    SNDRV_PCM_TSTAMP_TYPE_MONOTONIC_RAW,
    SNDRV_PCM_TSTAMP_TYPE_LAST = SNDRV_PCM_TSTAMP_TYPE_MONOTONIC_RAW,
};

/* (not here: channel maps, SNDRV_CHMAP_*) */

#define SNDRV_PCM_IOCTL_PVERSION      _IOR('A', 0x00, int)
#define SNDRV_PCM_IOCTL_INFO          _IOR('A', 0x01, struct snd_pcm_info)
#define SNDRV_PCM_IOCTL_TSTAMP        _IOW('A', 0x02, int)
#define SNDRV_PCM_IOCTL_TTSTAMP       _IOW('A', 0x03, int)
#define SNDRV_PCM_IOCTL_USER_PVERSION _IOW('A', 0x04, int)
#define SNDRV_PCM_IOCTL_HW_REFINE     _IOWR('A', 0x10, struct snd_pcm_hw_params)
#define SNDRV_PCM_IOCTL_HW_PARAMS     _IOWR('A', 0x11, struct snd_pcm_hw_params)
#define SNDRV_PCM_IOCTL_HW_FREE       _IO('A', 0x12)
#define SNDRV_PCM_IOCTL_SW_PARAMS     _IOWR('A', 0x13, struct snd_pcm_sw_params)
#define SNDRV_PCM_IOCTL_STATUS        _IOR('A', 0x20, struct snd_pcm_status)
#define SNDRV_PCM_IOCTL_DELAY         _IOR('A', 0x21, snd_pcm_sframes_t)
#define SNDRV_PCM_IOCTL_HWSYNC        _IO('A', 0x22)
#define SNDRV_PCM_IOCTL_SYNC_PTR      _IOWR('A', 0x23, struct snd_pcm_sync_ptr)
#define SNDRV_PCM_IOCTL_STATUS_EXT    _IOWR('A', 0x24, struct snd_pcm_status)
#define SNDRV_PCM_IOCTL_CHANNEL_INFO  _IOR('A', 0x32, struct snd_pcm_channel_info)
#define SNDRV_PCM_IOCTL_PREPARE       _IO('A', 0x40)
#define SNDRV_PCM_IOCTL_RESET         _IO('A', 0x41)
#define SNDRV_PCM_IOCTL_START         _IO('A', 0x42)
#define SNDRV_PCM_IOCTL_DROP          _IO('A', 0x43)
#define SNDRV_PCM_IOCTL_DRAIN         _IO('A', 0x44)
#define SNDRV_PCM_IOCTL_PAUSE         _IOW('A', 0x45, int)
#define SNDRV_PCM_IOCTL_REWIND        _IOW('A', 0x46, snd_pcm_uframes_t)
#define SNDRV_PCM_IOCTL_RESUME        _IO('A', 0x47)
#define SNDRV_PCM_IOCTL_XRUN          _IO('A', 0x48)
#define SNDRV_PCM_IOCTL_FORWARD       _IOW('A', 0x49, snd_pcm_uframes_t)
#define SNDRV_PCM_IOCTL_WRITEI_FRAMES _IOW('A', 0x50, struct snd_xferi)
#define SNDRV_PCM_IOCTL_READI_FRAMES  _IOR('A', 0x51, struct snd_xferi)
#define SNDRV_PCM_IOCTL_WRITEN_FRAMES _IOW('A', 0x52, struct snd_xfern)
#define SNDRV_PCM_IOCTL_READN_FRAMES  _IOR('A', 0x53, struct snd_xfern)
/* (not here: LINK 0x60, UNLINK 0x61: linked streams) */

/* ---- control: /dev/snd/controlCN ---- */

#define SNDRV_CTL_VERSION SNDRV_PROTOCOL_VERSION(2, 0, 9)

struct snd_ctl_card_info {
    int card;
    int pad;
    unsigned char id[16];
    unsigned char driver[16];
    unsigned char name[32];
    unsigned char longname[80];
    unsigned char reserved_[16];
    unsigned char mixername[80];
    unsigned char components[128];
};

typedef int snd_ctl_elem_type_t;
#define SNDRV_CTL_ELEM_TYPE_NONE       ((snd_ctl_elem_type_t)0)
#define SNDRV_CTL_ELEM_TYPE_BOOLEAN    ((snd_ctl_elem_type_t)1)
#define SNDRV_CTL_ELEM_TYPE_INTEGER    ((snd_ctl_elem_type_t)2)
#define SNDRV_CTL_ELEM_TYPE_ENUMERATED ((snd_ctl_elem_type_t)3)
#define SNDRV_CTL_ELEM_TYPE_BYTES      ((snd_ctl_elem_type_t)4)
#define SNDRV_CTL_ELEM_TYPE_IEC958     ((snd_ctl_elem_type_t)5)
#define SNDRV_CTL_ELEM_TYPE_INTEGER64  ((snd_ctl_elem_type_t)6)

typedef int snd_ctl_elem_iface_t;
#define SNDRV_CTL_ELEM_IFACE_CARD      ((snd_ctl_elem_iface_t)0)
#define SNDRV_CTL_ELEM_IFACE_HWDEP     ((snd_ctl_elem_iface_t)1)
#define SNDRV_CTL_ELEM_IFACE_MIXER     ((snd_ctl_elem_iface_t)2)
#define SNDRV_CTL_ELEM_IFACE_PCM       ((snd_ctl_elem_iface_t)3)
#define SNDRV_CTL_ELEM_IFACE_RAWMIDI   ((snd_ctl_elem_iface_t)4)
#define SNDRV_CTL_ELEM_IFACE_TIMER     ((snd_ctl_elem_iface_t)5)
#define SNDRV_CTL_ELEM_IFACE_SEQUENCER ((snd_ctl_elem_iface_t)6)

#define SNDRV_CTL_ELEM_ACCESS_READ      (1 << 0)
#define SNDRV_CTL_ELEM_ACCESS_WRITE     (1 << 1)
#define SNDRV_CTL_ELEM_ACCESS_READWRITE (SNDRV_CTL_ELEM_ACCESS_READ | SNDRV_CTL_ELEM_ACCESS_WRITE)
#define SNDRV_CTL_ELEM_ACCESS_VOLATILE  (1 << 2)
#define SNDRV_CTL_ELEM_ACCESS_TLV_READ  (1 << 4)
#define SNDRV_CTL_ELEM_ACCESS_TLV_WRITE (1 << 5)
#define SNDRV_CTL_ELEM_ACCESS_INACTIVE  (1 << 8)
#define SNDRV_CTL_ELEM_ACCESS_LOCK      (1 << 9)
#define SNDRV_CTL_ELEM_ACCESS_OWNER     (1 << 10)
#define SNDRV_CTL_ELEM_ACCESS_USER      (1 << 29)

#define SNDRV_CTL_POWER_D0     0x0000
#define SNDRV_CTL_POWER_D3hot  0x0300
#define SNDRV_CTL_POWER_D3cold 0x0301

#define SNDRV_CTL_ELEM_ID_NAME_MAXLEN 44

struct snd_ctl_elem_id {
    unsigned int numid;                 /* 0: look it up by the rest */
    snd_ctl_elem_iface_t iface;
    unsigned int device;
    unsigned int subdevice;
    unsigned char name[SNDRV_CTL_ELEM_ID_NAME_MAXLEN];
    unsigned int index;
};

struct snd_ctl_elem_list {
    unsigned int offset;                /* the first wanted */
    unsigned int space;                 /* room in pids */
    unsigned int used;                  /* filled */
    unsigned int count;                 /* all there are */
    struct snd_ctl_elem_id *pids;
    unsigned char reserved[50];
};

struct snd_ctl_elem_info {
    struct snd_ctl_elem_id id;
    snd_ctl_elem_type_t type;
    unsigned int access;                /* SNDRV_CTL_ELEM_ACCESS_* */
    unsigned int count;                 /* values */
    __kernel_pid_t owner;
    union {
        struct {
            long min, max, step;
        } integer;
        struct {
            long long min, max, step;
        } integer64;
        struct {
            unsigned int items;
            unsigned int item;
            char name[64];
            __u64 names_ptr;
            unsigned int names_length;
        } enumerated;
        unsigned char reserved[128];
    } value;
    unsigned char reserved[64];
};

struct snd_ctl_elem_value {
    struct snd_ctl_elem_id id;
    unsigned int indirect : 1;          /* (no longer used) */
    union {
        union {
            long value[128];
            long *value_ptr;
        } integer;
        union {
            long long value[64];
            long long *value_ptr;
        } integer64;
        union {
            unsigned int item[128];
            unsigned int *item_ptr;
        } enumerated;
        union {
            unsigned char data[512];
            unsigned char *data_ptr;
        } bytes;
        struct snd_aes_iec958 iec958;
    } value;
    unsigned char reserved[128];
};

struct snd_ctl_tlv {
    unsigned int numid;
    unsigned int length;                /* of tlv, in bytes (a multiple of 4) */
    unsigned int tlv[];
};

#define SNDRV_CTL_IOCTL_PVERSION              _IOR('U', 0x00, int)
#define SNDRV_CTL_IOCTL_CARD_INFO             _IOR('U', 0x01, struct snd_ctl_card_info)
#define SNDRV_CTL_IOCTL_ELEM_LIST             _IOWR('U', 0x10, struct snd_ctl_elem_list)
#define SNDRV_CTL_IOCTL_ELEM_INFO             _IOWR('U', 0x11, struct snd_ctl_elem_info)
#define SNDRV_CTL_IOCTL_ELEM_READ             _IOWR('U', 0x12, struct snd_ctl_elem_value)
#define SNDRV_CTL_IOCTL_ELEM_WRITE            _IOWR('U', 0x13, struct snd_ctl_elem_value)
#define SNDRV_CTL_IOCTL_ELEM_LOCK             _IOW('U', 0x14, struct snd_ctl_elem_id)
#define SNDRV_CTL_IOCTL_ELEM_UNLOCK           _IOW('U', 0x15, struct snd_ctl_elem_id)
#define SNDRV_CTL_IOCTL_SUBSCRIBE_EVENTS      _IOWR('U', 0x16, int)
/* (not here: ELEM_ADD 0x17, ELEM_REPLACE 0x18, ELEM_REMOVE 0x19: user controls;
   TLV_WRITE 0x1b, TLV_COMMAND 0x1c) */
#define SNDRV_CTL_IOCTL_TLV_READ              _IOWR('U', 0x1a, struct snd_ctl_tlv)
#define SNDRV_CTL_IOCTL_HWDEP_NEXT_DEVICE     _IOWR('U', 0x20, int)
#define SNDRV_CTL_IOCTL_PCM_NEXT_DEVICE       _IOR('U', 0x30, int)
#define SNDRV_CTL_IOCTL_PCM_INFO              _IOWR('U', 0x31, struct snd_pcm_info)
#define SNDRV_CTL_IOCTL_PCM_PREFER_SUBDEVICE  _IOW('U', 0x32, int)
#define SNDRV_CTL_IOCTL_RAWMIDI_NEXT_DEVICE   _IOWR('U', 0x40, int)
#define SNDRV_CTL_IOCTL_UMP_NEXT_DEVICE       _IOWR('U', 0x43, int)
#define SNDRV_CTL_IOCTL_POWER                 _IOWR('U', 0xd0, int)
#define SNDRV_CTL_IOCTL_POWER_STATE           _IOR('U', 0xd1, int)

/* read() on a control device: events, after SUBSCRIBE_EVENTS */
enum sndrv_ctl_event_type {
    SNDRV_CTL_EVENT_ELEM = 0,
};

#define SNDRV_CTL_EVENT_MASK_VALUE  (1 << 0)
#define SNDRV_CTL_EVENT_MASK_INFO   (1 << 1)
#define SNDRV_CTL_EVENT_MASK_ADD    (1 << 2)
#define SNDRV_CTL_EVENT_MASK_TLV    (1 << 3)
#define SNDRV_CTL_EVENT_MASK_REMOVE (~0U)

struct snd_ctl_event {
    int type;                           /* SNDRV_CTL_EVENT_* */
    union {
        struct {
            unsigned int mask;
            struct snd_ctl_elem_id id;
        } elem;
        unsigned char data8[60];
    } data;
};

/* <sound/tlv.h>'s, which alsa.c answers TLV_READ with */
#define SNDRV_CTL_TLVT_DB_MINMAX 4

#endif
