/* SPDX-License-Identifier: MPL-2.0 */
/*
 * limits.h - every size and time the core is built with, in one place.
 * Times are in milliseconds.
 */

#ifndef HARALD_CORE_LIMITS_H
#define HARALD_CORE_LIMITS_H

/* Pools. */
#define CORE_COMMANDS_MAX 16u  /* HCI commands queued, the one in flight included */
#define CORE_EVENTS_MAX 64u    /* events waiting for the platform to take them */
#define CORE_DEVICES_MAX 32u   /* devices one discovery remembers */
#define CORE_LINKS_MAX 8u      /* connections at a time */
#define CORE_CHANNELS_MAX 16u  /* L2CAP channels at a time, over all links */
#define CORE_LISTENERS_MAX 8u  /* PSMs listened on */
#define CORE_BONDS_MAX 16u     /* devices whose link keys the core holds */
#define CORE_CHANNEL_QUEUE 8u  /* received payloads one channel holds for its owner */

/* Data. */
#define CORE_L2CAP_MTU 672u    /* the largest L2CAP payload taken and sent: the protocol's default */
#define CORE_PDU_MAX (4u + CORE_L2CAP_MTU) /* an L2CAP PDU: its header and that payload */
#define CORE_BUFFERS 24u       /* PDU buffers, shared by every link, both directions */
#define CORE_FRAGMENT_MAX 1024u /* the largest HCI ACL data packet the core cuts PDUs into */

/* Text. */
#define CORE_NAME_SIZE 249u    /* a device name of 248 octets with its NUL */
#define CORE_FILE_SIZE 48u     /* a firmware file's name with its NUL */

/* Command handling. */
#define CORE_COMMAND_TIMEOUT 2000u          /* a command's completion in normal operation */
#define CORE_COMMAND_TIMEOUT_BRINGUP 10000u /* and during bring-up */
#define CORE_CREDIT_TIMEOUT 4000u           /* the controller allows no command for this long: it is dead */
#define CORE_COMMAND_TIMEOUTS_MAX 3u        /* consecutive command timeouts before the controller is reset */
#define CORE_BRINGUP_ATTEMPTS_MAX 3u        /* bring-ups in a row that may fail before giving up */
#define CORE_STOP_TIMEOUT 1000u             /* the Reset that core_stop() sends */

/* Discovery. */
#define CORE_INQUIRY_LENGTH 8u              /* in units of 1.28 s: 10.24 s */
#define CORE_INQUIRY_UNIT 1280u             /* one unit of the inquiry length */
#define CORE_INQUIRY_GRACE 5000u            /* past the inquiry length before it is given up */
#define CORE_NAMES_BUDGET 10240u            /* all the name requests of one discovery */
#define CORE_NAME_TIMEOUT 8000u             /* one name request */

/* Connections. */
#define CORE_CONNECT_TIMEOUT 30000u         /* paging a device, to Connection Complete */
#define CORE_DISCONNECT_TIMEOUT 2000u       /* Disconnect, to Disconnection Complete */
#define CORE_SETUP_TIMEOUT 4000u            /* each of the remote-feature reads after a connection comes up */

/* Security. */
#define CORE_SECURITY_TIMEOUT 60000u        /* raising a link's security, pairing included */
#define CORE_QUESTION_TIMEOUT 25000u        /* a pairing question: unanswered, it is a refusal */
#define CORE_KEY_SIZE_MINIMUM 7u            /* the shortest encryption key a link may use, in octets */

/* Service discovery. */
#define CORE_SDP_RESULT_MAX 4096u           /* the attribute lists one search may return, in octets */
#define CORE_SDP_RESPONSE_TIME 20000u       /* one response of the device's */
#define CORE_SDP_RECORDS_MAX 12u            /* records the service discovery server offers, its own not counted */
#define CORE_SDP_RECORD_MAX 512u            /* the longest record core_sdp_publish() takes, in octets, its sequence's header included */
#define CORE_SDP_DEPTH_MAX 8u               /* sequences and alternatives nested in a published record's attributes */

#define CORE_LINK_IDLE_TIME 5000u           /* a connection nothing uses is ended after this */

/* LE. Scan times are in units of 0.625 ms, connection intervals of 1.25 ms, supervision of 10 ms. */
#define CORE_LE_DISCOVERY_TIME 10240u       /* how long a discovery scans for LE devices */
#define CORE_LE_SCAN_INTERVAL 0x0060u       /* scanning for a discovery or a connection being made: every 60 ms */
#define CORE_LE_SCAN_WINDOW 0x0030u         /* for 30 ms */
#define CORE_LE_WAIT_SCAN_INTERVAL 0x00A0u  /* scanning for paired devices to come back, which goes on for as long as
                                               one is away: every 100 ms */
#define CORE_LE_WAIT_SCAN_WINDOW 0x0012u    /* for 11.25 ms. A controller has one radio: while it listens it sends no
                                               sound, and half the time (as above) left a stream to headphones half
                                               its packets. A working value: an eleventh of the time, in pieces too
                                               short to hear, and a device that advertises every 20 to 30 ms is
                                               still heard within a few windows */
#define CORE_LE_INTERVAL_MINIMUM 0x0018u    /* a new connection's interval: 30 ms */
#define CORE_LE_INTERVAL_MAXIMUM 0x0028u    /* to 50 ms */
#define CORE_LE_SUPERVISION 0x01F4u         /* a new connection is lost after 5 s of silence */
#define CORE_LE_INITIATE_TIME 10000u        /* LE Create Connection, to LE Connection Complete */
#define CORE_ATT_MTU 247u                   /* the largest attribute protocol PDU taken and sent */
#define CORE_ATT_RESPONSE_TIME 30000u       /* an attribute request, to its response */
#define CORE_GATT_RESULT_MAX 1024u          /* what one request to an attribute server may return, in octets */
#define CORE_GATT_VALUE_QUEUE 8u            /* notifications one link holds for the platform; the oldest is dropped */
#define CORE_SMP_RESPONSE_TIME 30000u       /* a step of an LE pairing */

/* L2CAP. */
#define CORE_CHANNEL_OPEN_TIME 40000u       /* a channel, from its request until it is open */
#define CORE_CHANNEL_CLOSE_TIME 5000u       /* a Disconnection Request, to its response */
#define CORE_CONFIGURATION_ROUNDS 2u        /* times a refused configuration is asked for again */

#endif /* HARALD_CORE_LIMITS_H */
