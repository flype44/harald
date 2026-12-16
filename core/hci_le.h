/* SPDX-License-Identifier: MPL-2.0 */
/*
 * hci_le.h - HCI wire formats of the LE commands and events the core uses
 * (Volume 4 Part E, 7.7.65 and 7.8). hci.h includes it.
 */

#ifndef HARALD_CORE_HCI_LE_H
#define HARALD_CORE_HCI_LE_H

#define HCI_LE_EVENT_MASK_SIZE 8u    /* the LE_Event_Mask */
#define HCI_LE_RANDOM_SIZE 8u        /* the Random_Number of LE Rand and of an encryption key */
#define HCI_LE_KEY_SIZE 16u          /* a Long_Term_Key */
#define HCI_LE_DATA_MAX 31u          /* the data of one advertising report */

/* LE command opcodes (OGF 0x08), and the two LE commands of the other groups. */
enum HciLeOpcode : UWORD
{
    HCI_WRITE_LE_HOST_SUPPORT = 0x0C6D,            /* struct HciWriteLeHostSupport */
    HCI_LE_SET_EVENT_MASK = 0x2001,                /* the LE_Event_Mask */
    HCI_LE_READ_BUFFER_SIZE = 0x2002,              /* returns struct HciLeBufferSize */
    HCI_LE_SET_SCAN_PARAMETERS = 0x200B,           /* struct HciLeSetScanParameters */
    HCI_LE_SET_SCAN_ENABLE = 0x200C,               /* struct HciLeSetScanEnable */
    HCI_LE_CREATE_CONNECTION = 0x200D,             /* struct HciLeCreateConnection */
    HCI_LE_CREATE_CONNECTION_CANCEL = 0x200E,      /* no parameters */
    HCI_LE_CONNECTION_UPDATE = 0x2013,             /* struct HciLeConnectionUpdate */
    HCI_LE_RAND = 0x2018,                          /* returns struct HciLeRandom */
    HCI_LE_ENABLE_ENCRYPTION = 0x2019,             /* struct HciLeEnableEncryption */
    HCI_LE_LONG_TERM_KEY_NEGATIVE_REPLY = 0x201B,  /* a Connection_Handle */
};

/* Subevent codes of the LE Meta event. */
enum HciLeSubevent : UBYTE
{
    HCI_LE_CONNECTION_COMPLETE = 0x01,        /* struct HciLeConnectionComplete */
    HCI_LE_ADVERTISING_REPORT = 0x02,         /* a count, then struct HciLeAdvertisingReport, data and RSSI each */
    HCI_LE_CONNECTION_UPDATE_COMPLETE = 0x03, /* struct HciLeConnectionUpdateComplete */
    HCI_LE_LONG_TERM_KEY_REQUEST = 0x05,      /* struct HciLeLongTermKeyRequest */
};

/* LE_Event_Mask bit numbers: the subevent code less one. */
enum HciLeMaskBit : UBYTE
{
    HCI_LE_MASK_CONNECTION_COMPLETE = 0,        /* LE Connection Complete */
    HCI_LE_MASK_ADVERTISING_REPORT = 1,         /* LE Advertising Report */
    HCI_LE_MASK_CONNECTION_UPDATE_COMPLETE = 2, /* LE Connection Update Complete */
    HCI_LE_MASK_LONG_TERM_KEY_REQUEST = 4,      /* LE Long Term Key Request */
};

/* Address types of LE commands and events. */
enum HciLeAddressType : UBYTE
{
    HCI_LE_ADDRESS_PUBLIC = 0,          /* Public Device Address */
    HCI_LE_ADDRESS_RANDOM = 1,          /* Random Device Address */
    HCI_LE_ADDRESS_PUBLIC_IDENTITY = 2, /* Public Identity Address, resolved by the controller */
    HCI_LE_ADDRESS_RANDOM_IDENTITY = 3, /* Random (static) Identity Address, resolved by the controller */
};

/* Event_Type of an advertising report. */
enum HciLeAdvertisingType : UBYTE
{
    HCI_LE_ADV_IND = 0,         /* connectable and scannable undirected advertising */
    HCI_LE_ADV_DIRECT_IND = 1,  /* connectable directed advertising */
    HCI_LE_ADV_SCAN_IND = 2,    /* scannable undirected advertising */
    HCI_LE_ADV_NONCONN_IND = 3, /* non-connectable undirected advertising */
    HCI_LE_SCAN_RSP = 4,        /* a scan response */
};

/* LE_Scan_Type. */
enum HciLeScanType : UBYTE
{
    HCI_LE_SCAN_PASSIVE = 0, /* listen only */
    HCI_LE_SCAN_ACTIVE = 1,  /* ask each advertiser for its scan response */
};

/* Role in LE Connection Complete. */
enum HciLeRole : UBYTE
{
    HCI_LE_ROLE_CENTRAL = 0,    /* we are the Central */
    HCI_LE_ROLE_PERIPHERAL = 1, /* we are the Peripheral */
};

/* Write LE Host Support. */
struct HCI_PACKED HciWriteLeHostSupport
{
    UBYTE supported; /* LE_Supported_Host: 1 = on */
    UBYTE unused;    /* 0 */
};

/* Return parameters of LE Read Buffer Size [v1]. */
struct HCI_PACKED HciLeBufferSize
{
    UBYTE  status;     /* Status */
    __le16 aclLength;  /* LE_ACL_Data_Packet_Length, 0: LE data shares the BR/EDR buffers */
    UBYTE  aclPackets; /* Total_Num_LE_ACL_Data_Packets */
};

/* LE Set Scan Parameters. */
struct HCI_PACKED HciLeSetScanParameters
{
    UBYTE  type;        /* LE_Scan_Type: an HciLeScanType */
    __le16 interval;    /* LE_Scan_Interval, in 0.625 ms */
    __le16 window;      /* LE_Scan_Window, in 0.625 ms */
    UBYTE  ownAddress;  /* Own_Address_Type: an HciLeAddressType */
    UBYTE  policy;      /* Scanning_Filter_Policy: 0 = every advertiser */
};

/* LE Set Scan Enable. */
struct HCI_PACKED HciLeSetScanEnable
{
    UBYTE enable;           /* LE_Scan_Enable */
    UBYTE filterDuplicates; /* Filter_Duplicates */
};

/* LE Create Connection. */
struct HCI_PACKED HciLeCreateConnection
{
    __le16 scanInterval;              /* LE_Scan_Interval, in 0.625 ms */
    __le16 scanWindow;                /* LE_Scan_Window, in 0.625 ms */
    UBYTE  policy;                    /* Initiator_Filter_Policy: 0 = the peer named here */
    UBYTE  peerType;                  /* Peer_Address_Type: an HciLeAddressType */
    UBYTE  peer[HCI_ADDRESS_SIZE];    /* Peer_Address */
    UBYTE  ownAddress;                /* Own_Address_Type */
    __le16 intervalMinimum;           /* Connection_Interval_Min, in 1.25 ms */
    __le16 intervalMaximum;           /* Connection_Interval_Max, in 1.25 ms */
    __le16 latency;                   /* Max_Latency, in connection events */
    __le16 supervision;               /* Supervision_Timeout, in 10 ms */
    __le16 lengthMinimum;             /* Min_CE_Length */
    __le16 lengthMaximum;             /* Max_CE_Length */
};

/* LE Connection Update. */
struct HCI_PACKED HciLeConnectionUpdate
{
    __le16 handle;          /* Connection_Handle */
    __le16 intervalMinimum; /* Connection_Interval_Min, in 1.25 ms */
    __le16 intervalMaximum; /* Connection_Interval_Max, in 1.25 ms */
    __le16 latency;         /* Max_Latency, in connection events */
    __le16 supervision;     /* Supervision_Timeout, in 10 ms */
    __le16 lengthMinimum;   /* Min_CE_Length */
    __le16 lengthMaximum;   /* Max_CE_Length */
};

/* Return parameters of LE Rand. */
struct HCI_PACKED HciLeRandom
{
    UBYTE status;                     /* Status */
    UBYTE random[HCI_LE_RANDOM_SIZE]; /* Random_Number */
};

/* LE Enable Encryption [v1]. */
struct HCI_PACKED HciLeEnableEncryption
{
    __le16 handle;                     /* Connection_Handle */
    UBYTE  random[HCI_LE_RANDOM_SIZE]; /* Random_Number */
    __le16 diversifier;                /* Encrypted_Diversifier */
    UBYTE  key[HCI_LE_KEY_SIZE];       /* Long_Term_Key */
};

/* LE Connection Complete subevent, subevent code first. */
struct HCI_PACKED HciLeConnectionComplete
{
    UBYTE  subevent;               /* Subevent_Code */
    UBYTE  status;                 /* Status */
    __le16 handle;                 /* Connection_Handle */
    UBYTE  role;                   /* Role: an HciLeRole */
    UBYTE  peerType;               /* Peer_Address_Type */
    UBYTE  peer[HCI_ADDRESS_SIZE]; /* Peer_Address */
    __le16 interval;               /* Connection_Interval, in 1.25 ms */
    __le16 latency;                /* Peripheral_Latency */
    __le16 supervision;            /* Supervision_Timeout, in 10 ms */
    UBYTE  accuracy;               /* Central_Clock_Accuracy */
};

/* One report of the LE Advertising Report subevent; its data and then its RSSI octet follow. */
struct HCI_PACKED HciLeAdvertisingReport
{
    UBYTE type;                      /* Event_Type: an HciLeAdvertisingType */
    UBYTE addressType;               /* Address_Type */
    UBYTE address[HCI_ADDRESS_SIZE]; /* Address */
    UBYTE length;                    /* Data_Length */
};

/* LE Connection Update Complete subevent, subevent code first. */
struct HCI_PACKED HciLeConnectionUpdateComplete
{
    UBYTE  subevent;    /* Subevent_Code */
    UBYTE  status;      /* Status */
    __le16 handle;      /* Connection_Handle */
    __le16 interval;    /* Connection_Interval, in 1.25 ms */
    __le16 latency;     /* Peripheral_Latency */
    __le16 supervision; /* Supervision_Timeout, in 10 ms */
};

/* LE Long Term Key Request subevent, subevent code first. */
struct HCI_PACKED HciLeLongTermKeyRequest
{
    UBYTE  subevent;                   /* Subevent_Code */
    __le16 handle;                     /* Connection_Handle */
    UBYTE  random[HCI_LE_RANDOM_SIZE]; /* Random_Number */
    __le16 diversifier;                /* Encrypted_Diversifier */
};

/* Encryption Key Refresh Complete event. */
struct HCI_PACKED HciEncryptionKeyRefreshComplete
{
    UBYTE  status; /* Status */
    __le16 handle; /* Connection_Handle */
};

_Static_assert(sizeof(struct HciLeBufferSize) == 4, "HciLeBufferSize");
_Static_assert(sizeof(struct HciLeSetScanParameters) == 7, "HciLeSetScanParameters");
_Static_assert(sizeof(struct HciLeCreateConnection) == 25, "HciLeCreateConnection");
_Static_assert(sizeof(struct HciLeConnectionUpdate) == 14, "HciLeConnectionUpdate");
_Static_assert(sizeof(struct HciLeRandom) == 9, "HciLeRandom");
_Static_assert(sizeof(struct HciLeEnableEncryption) == 28, "HciLeEnableEncryption");
_Static_assert(sizeof(struct HciLeConnectionComplete) == 19, "HciLeConnectionComplete");
_Static_assert(sizeof(struct HciLeAdvertisingReport) == 9, "HciLeAdvertisingReport");
_Static_assert(sizeof(struct HciLeConnectionUpdateComplete) == 10, "HciLeConnectionUpdateComplete");
_Static_assert(sizeof(struct HciLeLongTermKeyRequest) == 13, "HciLeLongTermKeyRequest");

#endif /* HARALD_CORE_HCI_LE_H */
