/* SPDX-License-Identifier: MPL-2.0 */
/*
 * avdtp_wire.h - the wire formats of the audio source: AVDTP 1.3 signals
 * (section 8), the A2DP 1.4.1 codec information of SBC (4.3.2) and its
 * error codes (5.1.3), and the media packet's headers (AVDTP 7.2.1,
 * A2DP 4.3.3 and 4.3.4). Every multi-octet number is big-endian.
 *
 * A signal is a header octet (transaction label, packet type, message
 * type), the signal identifier, then its parameters; a start packet has
 * the number of packets between the two (8.4). The fixed headers are the
 * packed structs here; the parameters, whose shape the peer decides
 * (service capabilities, endpoint lists), are walked with the reader
 * (core/reader.h).
 */

#ifndef HARALD_AUDIO_AVDTP_WIRE_H
#define HARALD_AUDIO_AVDTP_WIRE_H

#include <byteorder.h>
#include <types.h>

#define AVDTP_PACKED __attribute__((packed))

#define AVDTP_LABEL_SHIFT 4u       /* the transaction label sits in the header octet's top four bits */
#define AVDTP_LABEL_MASK 0x0Fu     /* a transaction label */
#define AVDTP_PACKET_SHIFT 2u      /* the packet type sits above the message type */
#define AVDTP_PACKET_MASK 0x03u    /* a packet type */
#define AVDTP_MESSAGE_MASK 0x03u   /* a message type */
#define AVDTP_SIGNAL_MASK 0x3Fu    /* a signal identifier; the two bits above it are RFA */
#define AVDTP_SEID_SHIFT 2u        /* a SEID sits in an octet's top six bits */
#define AVDTP_SEID_MASK 0x3Fu      /* a SEID */
#define AVDTP_SEID_FORBIDDEN 0x00u /* no SEID may be 0 (8.20.1) */
#define AVDTP_SEID_RESERVED 0x3Fu  /* nor 0x3F */
#define AVDTP_IN_USE 0x02u         /* Discover: the In Use bit of the SEID octet */
#define AVDTP_MEDIA_SHIFT 4u       /* a media type sits in an octet's top four bits */
#define AVDTP_TSEP_SINK 0x08u      /* Discover: the TSEP bit, set for a sink */
#define AVDTP_SINGLE_HEADER 2u     /* a single packet's header: header octet and signal identifier */
#define AVDTP_START_HEADER 3u      /* a start packet's: header octet, number of packets, signal identifier */
#define AVDTP_FOLLOW_HEADER 1u     /* a continue or end packet's: the header octet */
#define AVDTP_CAPABILITY_HEADER 2u /* a service capability's: category and length (LOSC) */
#define AVDTP_CODEC_HEADER 2u      /* a media codec capability's own: media type and codec type */
#define AVDTP_PACKETS_MAX 0xFFu    /* NOSP: the most packets a message is split into */
#define AVDTP_VERSION_ALL_CAPABILITIES 0x0103u /* the AVDTP version that brought Get All Capabilities (GAVDP 3.1.1) */

#define AVDTP_SEID_OF(octet) ((UBYTE)(((octet) >> AVDTP_SEID_SHIFT) & AVDTP_SEID_MASK)) /* the SEID an octet holds */
#define AVDTP_SEID_OCTET(seid) ((UBYTE)((seid) << AVDTP_SEID_SHIFT))                    /* an octet that holds a SEID */

/* Packet types (8.4.2). */
enum AvdtpPacket : UBYTE
{
    AVDTP_PACKET_SINGLE = 0,   /* a whole message */
    AVDTP_PACKET_START = 1,    /* the first of a fragmented message */
    AVDTP_PACKET_CONTINUE = 2, /* one in the middle */
    AVDTP_PACKET_END = 3,      /* the last */
};

/* Message types (8.4.3). */
enum AvdtpMessage : UBYTE
{
    AVDTP_COMMAND = 0,        /* a command */
    AVDTP_GENERAL_REJECT = 1, /* the answer to a command whose signal identifier is not known */
    AVDTP_ACCEPT = 2,         /* the command was carried out */
    AVDTP_REJECT = 3,         /* it was refused: an error code follows */
};

/* Signal identifiers (8.5, Table 8.6). */
enum AvdtpSignal : UBYTE
{
    AVDTP_RESERVED = 0x00,              /* no signal: such a message is dropped */
    AVDTP_DISCOVER = 0x01,              /* the endpoints of a device */
    AVDTP_GET_CAPABILITIES = 0x02,      /* an endpoint's basic capabilities */
    AVDTP_SET_CONFIGURATION = 0x03,     /* configure an endpoint */
    AVDTP_GET_CONFIGURATION = 0x04,     /* an endpoint's configuration */
    AVDTP_RECONFIGURE = 0x05,           /* change an open stream's codec */
    AVDTP_OPEN = 0x06,                  /* open a configured stream */
    AVDTP_START = 0x07,                 /* start streaming */
    AVDTP_CLOSE = 0x08,                 /* release a stream */
    AVDTP_SUSPEND = 0x09,               /* stop streaming, keep the stream */
    AVDTP_ABORT = 0x0A,                 /* back to idle from any state */
    AVDTP_SECURITY_CONTROL = 0x0B,      /* content protection's own messages */
    AVDTP_GET_ALL_CAPABILITIES = 0x0C,  /* an endpoint's capabilities, all of them (1.3) */
    AVDTP_DELAY_REPORT = 0x0D,          /* the sink's delay (1.3) */
    AVDTP_SIGNAL_LAST = 0x0D,           /* the highest signal identifier there is */
};

/* Error codes: AVDTP 8.20.6.2, and A2DP's for SBC (5.1.3, Table 5.5). */
enum AvdtpError : UBYTE
{
    AVDTP_OK = 0x00,                             /* no error: not on the wire */
    AVDTP_BAD_HEADER_FORMAT = 0x01,              /* the header is wrong */
    AVDTP_BAD_LENGTH = 0x11,                     /* the length is not the one the command has */
    AVDTP_BAD_ACP_SEID = 0x12,                   /* no such endpoint */
    AVDTP_SEP_IN_USE = 0x13,                     /* the endpoint is configured already */
    AVDTP_SEP_NOT_IN_USE = 0x14,                 /* the endpoint is not configured */
    AVDTP_BAD_SERV_CATEGORY = 0x17,              /* a service category AVDTP does not define */
    AVDTP_BAD_PAYLOAD_FORMAT = 0x18,             /* the parameters are wrong in another way */
    AVDTP_NOT_SUPPORTED_COMMAND = 0x19,          /* the command is not supported */
    AVDTP_INVALID_CAPABILITIES = 0x1A,           /* Reconfigure names a transport service */
    AVDTP_BAD_MEDIA_TRANSPORT_FORMAT = 0x23,     /* the media transport capability is wrong */
    AVDTP_BAD_CP_FORMAT = 0x27,                  /* the content protection capability is wrong */
    AVDTP_UNSUPPORTED_CONFIGURATION = 0x29,      /* the configuration is not supported */
    AVDTP_BAD_STATE = 0x31,                      /* not in this state; also both sides sent the same command (9.11) */
    A2DP_INVALID_CODEC_TYPE = 0xC1,              /* the codec type is not one there is */
    A2DP_NOT_SUPPORTED_CODEC_TYPE = 0xC2,        /* the codec type is not supported */
    A2DP_INVALID_SAMPLING_FREQUENCY = 0xC3,      /* none or several sampling frequencies */
    A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY = 0xC4, /* the sampling frequency is not supported */
    A2DP_INVALID_CHANNEL_MODE = 0xC5,            /* none or several channel modes */
    A2DP_NOT_SUPPORTED_CHANNEL_MODE = 0xC6,      /* the channel mode is not supported */
    A2DP_INVALID_SUBBANDS = 0xC7,                /* none or several numbers of subbands */
    A2DP_NOT_SUPPORTED_SUBBANDS = 0xC8,          /* the number of subbands is not supported */
    A2DP_INVALID_ALLOCATION_METHOD = 0xC9,       /* none or several allocation methods */
    A2DP_NOT_SUPPORTED_ALLOCATION_METHOD = 0xCA, /* the allocation method is not supported */
    A2DP_INVALID_MINIMUM_BITPOOL = 0xCB,         /* the minimum bitpool is out of range */
    A2DP_NOT_SUPPORTED_MINIMUM_BITPOOL = 0xCC,   /* the minimum bitpool is not supported */
    A2DP_INVALID_MAXIMUM_BITPOOL = 0xCD,         /* the maximum bitpool is out of range */
    A2DP_INVALID_BLOCK_LENGTH = 0xDD,            /* none or several block lengths */
    A2DP_INVALID_CP_TYPE = 0xE0,                 /* the content protection type is not supported */
};

/* Service categories (8.21.1, Table 8.47). */
enum AvdtpCategory : UBYTE
{
    AVDTP_CATEGORY_NONE = 0x00,               /* no category: a reject that names none */
    AVDTP_CATEGORY_MEDIA_TRANSPORT = 0x01,    /* the basic service */
    AVDTP_CATEGORY_REPORTING = 0x02,          /* RTCP reports */
    AVDTP_CATEGORY_RECOVERY = 0x03,           /* RTP-FEC */
    AVDTP_CATEGORY_CONTENT_PROTECTION = 0x04, /* a content protection scheme */
    AVDTP_CATEGORY_HEADER_COMPRESSION = 0x05, /* robust header compression */
    AVDTP_CATEGORY_MULTIPLEXING = 0x06,       /* the multiplexing service */
    AVDTP_CATEGORY_MEDIA_CODEC = 0x07,        /* the codec and its parameters */
    AVDTP_CATEGORY_DELAY_REPORTING = 0x08,    /* delay reports (1.3); not a basic capability */
    AVDTP_CATEGORY_LAST = 0x08,               /* the highest category there is */
};

/* Media types (Assigned Numbers 6.3.1). */
enum AvdtpMediaType : UBYTE
{
    AVDTP_MEDIA_AUDIO = 0x0, /* audio */
};

/* Audio codec types (Assigned Numbers 6.5.1). */
enum A2dpCodec : UBYTE
{
    A2DP_CODEC_SBC = 0x00,    /* SBC: the mandatory codec */
    A2DP_CODEC_ATRAC = 0x04,  /* the highest of the assigned standard codecs (MPEG-1,2; AAC; USAC; ATRAC) */
    A2DP_CODEC_VENDOR = 0xFF, /* vendor specific */
};

/* The SBC codec information's bits (A2DP 4.3.2, Figure 4.1). */
enum A2dpSbcBit : UBYTE
{
    A2DP_SBC_16000 = 0x80,          /* octet 0: 16 kHz */
    A2DP_SBC_32000 = 0x40,          /* 32 kHz */
    A2DP_SBC_44100 = 0x20,          /* 44.1 kHz */
    A2DP_SBC_48000 = 0x10,          /* 48 kHz */
    A2DP_SBC_FREQUENCIES = 0xF0,    /* all sampling frequencies */
    A2DP_SBC_MONO = 0x08,           /* octet 0: mono */
    A2DP_SBC_DUAL_CHANNEL = 0x04,   /* dual channel */
    A2DP_SBC_STEREO = 0x02,         /* stereo */
    A2DP_SBC_JOINT_STEREO = 0x01,   /* joint stereo */
    A2DP_SBC_MODES = 0x0F,          /* all channel modes */
    A2DP_SBC_BLOCKS_4 = 0x80,       /* octet 1: block length 4 */
    A2DP_SBC_BLOCKS_8 = 0x40,       /* 8 */
    A2DP_SBC_BLOCKS_12 = 0x20,      /* 12 */
    A2DP_SBC_BLOCKS_16 = 0x10,      /* 16 */
    A2DP_SBC_BLOCK_LENGTHS = 0xF0,  /* all block lengths */
    A2DP_SBC_SUBBANDS_4 = 0x08,     /* octet 1: 4 subbands */
    A2DP_SBC_SUBBANDS_8 = 0x04,     /* 8 subbands */
    A2DP_SBC_SUBBANDS = 0x0C,       /* both */
    A2DP_SBC_SNR = 0x02,            /* octet 1: the SNR allocation method */
    A2DP_SBC_LOUDNESS = 0x01,       /* the loudness allocation method */
    A2DP_SBC_ALLOCATIONS = 0x03,    /* both */
};

#define A2DP_BITPOOL_LOWEST 2u     /* the lowest bitpool value there is (4.3.2.6) */
#define A2DP_BITPOOL_HIGHEST 250u  /* the highest */

/* The SBC codec information elements (A2DP 4.3.2). */
struct A2dpSbc
{
    UBYTE frequencyMode; /* sampling frequencies (top four bits) and channel modes (bottom four) */
    UBYTE blocksBands;   /* block lengths, subbands, allocation methods */
    UBYTE minimum;       /* the lowest bitpool */
    UBYTE maximum;       /* the highest bitpool */
} AVDTP_PACKED;

/* A media codec capability of SBC, whole (AVDTP 8.21.5). */
struct AvdtpSbcCapability
{
    UBYTE          category;  /* AVDTP_CATEGORY_MEDIA_CODEC */
    UBYTE          length;    /* LOSC: what follows */
    UBYTE          mediaType; /* the media type in the top four bits */
    UBYTE          codec;     /* A2DP_CODEC_SBC */
    struct A2dpSbc sbc;       /* the codec information elements */
} AVDTP_PACKED;

/* The capabilities the source sends: media transport, then the codec (8.21). */
struct AvdtpCapabilities
{
    UBYTE                     transport; /* AVDTP_CATEGORY_MEDIA_TRANSPORT */
    UBYTE                     empty;     /* its LOSC: 0 */
    struct AvdtpSbcCapability codec;     /* the media codec */
} AVDTP_PACKED;

/* Set Configuration's parameters as the source sends them (8.9.1). */
struct AvdtpSetConfiguration
{
    UBYTE                    acceptor;     /* the sink's SEID, shifted */
    UBYTE                    initiator;    /* the source's own, shifted */
    struct AvdtpCapabilities capabilities; /* what is configured */
} AVDTP_PACKED;

/* One endpoint in a Discover answer (8.6.2). */
struct AvdtpEndpoint
{
    UBYTE seid; /* the SEID, shifted, and the In Use bit */
    UBYTE type; /* the media type, shifted, and the TSEP bit */
} AVDTP_PACKED;

/* A reject that names what failed first: a category or a SEID (8.9.3, 8.13.3). */
struct AvdtpRejectNaming
{
    UBYTE what;  /* the service category, or the SEID shifted */
    UBYTE error; /* an enum AvdtpError */
} AVDTP_PACKED;

/* The media packet's headers: RTP's fixed header (AVDTP 7.2.1, RFC 3550)
 * and the SBC payload header (A2DP 4.3.4). */
struct AvdtpMediaHeader
{
    UBYTE  flags;     /* version 2, no padding, no extension, no CSRC */
    UBYTE  type;      /* the marker bit (0) and the payload type */
    __be16 sequence;  /* one more each packet */
    __be32 timestamp; /* the first sample's, in samples at the stream's rate */
    __be32 source;    /* SSRC */
    UBYTE  frames;    /* the SBC payload header: F, S, L, RFA, number of frames */
} AVDTP_PACKED;

#define AVDTP_RTP_VERSION 0x80u     /* the flags octet: version 2 in the top two bits, all else 0 */
#define A2DP_FRAMES_MASK 0x0Fu      /* the payload header's number of frames */

_Static_assert(sizeof(struct A2dpSbc) == 4, "A2dpSbc");
_Static_assert(sizeof(struct AvdtpSbcCapability) == 8, "AvdtpSbcCapability");
_Static_assert(sizeof(struct AvdtpCapabilities) == 10, "AvdtpCapabilities");
_Static_assert(sizeof(struct AvdtpSetConfiguration) == 12, "AvdtpSetConfiguration");
_Static_assert(sizeof(struct AvdtpEndpoint) == 2, "AvdtpEndpoint");
_Static_assert(sizeof(struct AvdtpRejectNaming) == 2, "AvdtpRejectNaming");
_Static_assert(sizeof(struct AvdtpMediaHeader) == 13, "AvdtpMediaHeader");

#endif /* HARALD_AUDIO_AVDTP_WIRE_H */
