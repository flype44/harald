/* SPDX-License-Identifier: MPL-2.0 */
/*
 * hci.h - HCI wire formats: packet headers, opcodes, event codes and the
 * parameters of the commands and events the core uses.
 *
 * Every structure is the layout on the wire: packed, with field types that
 * name the byte order. Read and write the multi-octet fields with le16()
 * and le32(), and lay a structure over a buffer only after its length has
 * been checked. Names follow the Core Specification, Volume 4 Part E.
 */

#ifndef HARALD_CORE_HCI_H
#define HARALD_CORE_HCI_H

#include <byteorder.h>
#include <types.h>

#define HCI_PACKED __attribute__((packed))

/* The first octet of a packet as the transport carries it. */
enum HciPacketType : UBYTE
{
    HCI_PACKET_COMMAND = 1, /* HCI Command packet */
    HCI_PACKET_ACL = 2,     /* HCI ACL Data packet */
    HCI_PACKET_EVENT = 4,   /* HCI Event packet */
};

#define HCI_PARAMETERS_MAX 255u /* parameters of one command or event */
#define HCI_ADDRESS_SIZE 6u     /* a BD_ADDR, least significant octet first */
#define HCI_CLASS_SIZE 3u       /* a Class_Of_Device */
#define HCI_FEATURES_SIZE 8u    /* one page of LMP features */
#define HCI_COMMANDS_SIZE 64u   /* the Supported_Commands of Read Local Supported Commands [v1] */
#define HCI_NAME_SIZE 248u      /* a Local_Name or Remote_Name */
#define HCI_EIR_SIZE 240u       /* an Extended_Inquiry_Response */
#define HCI_LAP_SIZE 3u         /* an inquiry access code's LAP */
#define HCI_EVENT_MASK_SIZE 8u  /* an Event_Mask */

/* HCI Command packet header. */
struct HciCommandHeader
{
    __le16 opcode; /* OGF in bits 10-15, OCF in bits 0-9 */
    UBYTE  length; /* Parameter_Total_Length */
} HCI_PACKED;

/* HCI ACL Data packet header. */
struct HciAclHeader
{
    __le16 handle; /* Connection_Handle in bits 0-11, Packet_Boundary in 12-13, Broadcast in 14-15 */
    __le16 length; /* Data_Total_Length */
} HCI_PACKED;

#define HCI_ACL_BOUNDARY_SHIFT 12u /* where the Packet_Boundary flag sits */
#define HCI_ACL_BOUNDARY_MASK 0x3u
#define HCI_ACL_BROADCAST_SHIFT 14u /* where the Broadcast flag sits */

/* Packet_Boundary flag values. */
enum HciAclBoundary : UBYTE
{
    HCI_ACL_START_NO_FLUSH = 0, /* first fragment, not automatically flushable; host to controller only */
    HCI_ACL_CONTINUE = 1,       /* continuing fragment */
    HCI_ACL_START = 2,          /* first fragment, automatically flushable */
};

/* HCI Event packet header. */
struct HciEventHeader
{
    UBYTE code;   /* Event_Code */
    UBYTE length; /* Parameter_Total_Length */
} HCI_PACKED;

#define HCI_OPCODE(ogf, ocf) ((UWORD)(((ogf) << 10) | (ocf)))
#define HCI_OGF_VENDOR 0x3Fu /* the vendor-specific command group */

/* Command opcodes. */
enum HciOpcode : UWORD
{
    HCI_NO_OPERATION = 0x0000,                       /* in an event: no command is answered */
    HCI_INQUIRY = 0x0401,                            /* struct HciInquiry */
    HCI_INQUIRY_CANCEL = 0x0402,                     /* no parameters */
    HCI_CREATE_CONNECTION = 0x0405,                  /* struct HciCreateConnection */
    HCI_DISCONNECT = 0x0406,                         /* struct HciDisconnect */
    HCI_CREATE_CONNECTION_CANCEL = 0x0408,           /* a BD_ADDR */
    HCI_ACCEPT_CONNECTION_REQUEST = 0x0409,          /* struct HciAcceptConnectionRequest */
    HCI_REJECT_CONNECTION_REQUEST = 0x040A,          /* struct HciRejectConnectionRequest */
    HCI_LINK_KEY_REQUEST_REPLY = 0x040B,             /* struct HciLinkKeyReply */
    HCI_LINK_KEY_REQUEST_NEGATIVE_REPLY = 0x040C,    /* a BD_ADDR */
    HCI_PIN_CODE_REQUEST_REPLY = 0x040D,             /* struct HciPinCodeReply */
    HCI_PIN_CODE_REQUEST_NEGATIVE_REPLY = 0x040E,    /* a BD_ADDR */
    HCI_AUTHENTICATION_REQUESTED = 0x0411,           /* a Connection_Handle */
    HCI_SET_CONNECTION_ENCRYPTION = 0x0413,          /* struct HciSetConnectionEncryption */
    HCI_REMOTE_NAME_REQUEST = 0x0419,                /* struct HciRemoteNameRequest */
    HCI_REMOTE_NAME_REQUEST_CANCEL = 0x041A,         /* a BD_ADDR */
    HCI_READ_REMOTE_SUPPORTED_FEATURES = 0x041B,     /* a Connection_Handle */
    HCI_READ_REMOTE_EXTENDED_FEATURES = 0x041C,      /* struct HciReadRemoteExtendedFeatures */
    HCI_IO_CAPABILITY_REQUEST_REPLY = 0x042B,        /* struct HciIoCapabilityReply */
    HCI_USER_CONFIRMATION_REQUEST_REPLY = 0x042C,    /* a BD_ADDR */
    HCI_USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY = 0x042D, /* a BD_ADDR */
    HCI_USER_PASSKEY_REQUEST_REPLY = 0x042E,         /* struct HciPasskeyReply */
    HCI_USER_PASSKEY_REQUEST_NEGATIVE_REPLY = 0x042F, /* a BD_ADDR */
    HCI_IO_CAPABILITY_REQUEST_NEGATIVE_REPLY = 0x0434, /* struct HciRejectConnectionRequest: a BD_ADDR and a reason */
    HCI_WRITE_DEFAULT_LINK_POLICY_SETTINGS = 0x080F, /* a 16-bit HciLinkPolicy set */
    HCI_SET_EVENT_MASK = 0x0C01,                     /* an Event_Mask */
    HCI_RESET = 0x0C03,                              /* no parameters */
    HCI_WRITE_LOCAL_NAME = 0x0C13,                   /* a Local_Name */
    HCI_WRITE_CONNECTION_ACCEPT_TIMEOUT = 0x0C16,    /* 16 bits, in slots */
    HCI_WRITE_SCAN_ENABLE = 0x0C1A,                  /* an HciScanEnable */
    HCI_WRITE_CLASS_OF_DEVICE = 0x0C24,              /* a Class_Of_Device */
    HCI_WRITE_INQUIRY_MODE = 0x0C45,                 /* an HciInquiryMode */
    HCI_WRITE_EXTENDED_INQUIRY_RESPONSE = 0x0C52,    /* struct HciWriteExtendedInquiryResponse */
    HCI_WRITE_SIMPLE_PAIRING_MODE = 0x0C56,          /* one octet, 1 = on */
    HCI_READ_LOCAL_VERSION_INFORMATION = 0x1001,     /* returns struct HciLocalVersion */
    HCI_READ_LOCAL_SUPPORTED_COMMANDS = 0x1002,      /* returns struct HciLocalCommands */
    HCI_READ_LOCAL_SUPPORTED_FEATURES = 0x1003,      /* returns struct HciLocalFeatures */
    HCI_READ_LOCAL_EXTENDED_FEATURES = 0x1004,       /* a page number; returns struct HciLocalExtendedFeatures */
    HCI_READ_BUFFER_SIZE = 0x1005,                   /* returns struct HciBufferSize */
    HCI_READ_BD_ADDR = 0x1009,                       /* returns struct HciLocalAddress */
    HCI_READ_RSSI = 0x1405,                          /* a Connection_Handle; returns struct HciRssi */
    HCI_READ_ENCRYPTION_KEY_SIZE = 0x1408,           /* a Connection_Handle; returns struct HciEncryptionKeySize */
};

/* Event codes. */
enum HciEventCode : UBYTE
{
    HCI_EVENT_INQUIRY_COMPLETE = 0x01,             /* a status */
    HCI_EVENT_INQUIRY_RESULT = 0x02,               /* a count and the responses */
    HCI_EVENT_CONNECTION_COMPLETE = 0x03,          /* struct HciConnectionComplete */
    HCI_EVENT_CONNECTION_REQUEST = 0x04,           /* struct HciConnectionRequest */
    HCI_EVENT_DISCONNECTION_COMPLETE = 0x05,       /* struct HciDisconnectionComplete */
    HCI_EVENT_AUTHENTICATION_COMPLETE = 0x06,      /* struct HciAuthenticationComplete */
    HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE = 0x07, /* struct HciRemoteNameRequestComplete */
    HCI_EVENT_ENCRYPTION_CHANGE = 0x08,            /* struct HciEncryptionChange */
    HCI_EVENT_REMOTE_FEATURES_COMPLETE = 0x0B,     /* struct HciRemoteFeaturesComplete */
    HCI_EVENT_COMMAND_COMPLETE = 0x0E,             /* struct HciCommandComplete, return parameters */
    HCI_EVENT_COMMAND_STATUS = 0x0F,               /* struct HciCommandStatus */
    HCI_EVENT_HARDWARE_ERROR = 0x10,               /* a hardware code */
    HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS = 0x13,  /* a count, struct HciCompletedPackets each */
    HCI_EVENT_PIN_CODE_REQUEST = 0x16,             /* a BD_ADDR */
    HCI_EVENT_LINK_KEY_REQUEST = 0x17,             /* a BD_ADDR */
    HCI_EVENT_LINK_KEY_NOTIFICATION = 0x18,        /* struct HciLinkKeyNotification */
    HCI_EVENT_INQUIRY_RESULT_WITH_RSSI = 0x22,     /* a count and the responses */
    HCI_EVENT_REMOTE_EXTENDED_FEATURES_COMPLETE = 0x23, /* struct HciRemoteExtendedFeaturesComplete */
    HCI_EVENT_EXTENDED_INQUIRY_RESULT = 0x2F,      /* a count of 1 and the response */
    HCI_EVENT_IO_CAPABILITY_REQUEST = 0x31,        /* a BD_ADDR */
    HCI_EVENT_IO_CAPABILITY_RESPONSE = 0x32,       /* struct HciIoCapabilityReply */
    HCI_EVENT_USER_CONFIRMATION_REQUEST = 0x33,    /* struct HciPasskeyReply: a BD_ADDR and the number */
    HCI_EVENT_USER_PASSKEY_REQUEST = 0x34,         /* a BD_ADDR */
    HCI_EVENT_SIMPLE_PAIRING_COMPLETE = 0x36,      /* struct HciSimplePairingComplete */
    HCI_EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE = 0x30, /* struct HciEncryptionKeyRefreshComplete */
    HCI_EVENT_USER_PASSKEY_NOTIFICATION = 0x3B,    /* struct HciPasskeyReply: a BD_ADDR and the passkey */
    HCI_EVENT_REMOTE_HOST_FEATURES = 0x3D,         /* struct HciRemoteHostFeatures */
    HCI_EVENT_LE_META = 0x3E,                      /* a subevent code (enum HciLeSubevent) and its parameters */
};

/* Status and reason codes (Volume 1 Part F) the core names. */
enum HciStatus : UBYTE
{
    HCI_SUCCESS = 0x00,                       /* no error */
    HCI_UNKNOWN_COMMAND = 0x01,               /* Unknown HCI Command */
    HCI_PAGE_TIMEOUT = 0x04,                  /* Page Timeout */
    HCI_AUTHENTICATION_FAILURE = 0x05,        /* Authentication Failure */
    HCI_KEY_MISSING = 0x06,                   /* PIN or Key Missing */
    HCI_COMMAND_DISALLOWED = 0x0C,            /* Command Disallowed */
    HCI_ACCEPT_TIMEOUT = 0x10,                /* Connection Accept Timeout Exceeded */
    HCI_REJECTED_LIMITED_RESOURCES = 0x0D,    /* Connection Rejected due to Limited Resources */
    HCI_REJECTED_SECURITY = 0x0E,             /* Connection Rejected Due To Security Reasons */
    HCI_REMOTE_USER_TERMINATED = 0x13,        /* Remote User Terminated Connection */
    HCI_PAIRING_NOT_ALLOWED = 0x18,           /* Pairing Not Allowed */
    HCI_REMOTE_POWER_OFF = 0x15,              /* Remote Device Terminated Connection due to Power Off */
    HCI_LOCAL_HOST_TERMINATED = 0x16,         /* Connection Terminated By Local Host */
    HCI_REPEATED_ATTEMPTS = 0x17,             /* Repeated Attempts */
    HCI_UNSPECIFIED_ERROR = 0x1F,             /* Unspecified Error */
    HCI_RESPONSE_TIMEOUT = 0x22,              /* LMP Response Timeout / LL Response Timeout */
};

/* HCI_Version and LMP_Version numbers the core tells apart. */
enum HciVersion : UBYTE
{
    HCI_VERSION_1_1 = 1, /* Core Specification 1.1 */
    HCI_VERSION_1_2 = 2, /* Core Specification 1.2 */
};

/* Command Complete event, before the return parameters. */
struct HciCommandComplete
{
    UBYTE  commands; /* Num_HCI_Command_Packets */
    __le16 opcode;   /* Command_Opcode */
} HCI_PACKED;

/* Command Status event. */
struct HciCommandStatus
{
    UBYTE  status;   /* 0: the command is under way */
    UBYTE  commands; /* Num_HCI_Command_Packets */
    __le16 opcode;   /* Command_Opcode */
} HCI_PACKED;

/* Return parameters of Read Local Version Information. */
struct HciLocalVersion
{
    UBYTE  status;        /* Status */
    UBYTE  hciVersion;    /* HCI_Version */
    __le16 hciSubversion; /* HCI_Subversion, the "HCI revision" */
    UBYTE  lmpVersion;    /* LMP_Version */
    __le16 company;       /* Company_Identifier */
    __le16 lmpSubversion; /* LMP_Subversion */
} HCI_PACKED;

/* Return parameters of Read Local Supported Commands [v1]. */
struct HciLocalCommands
{
    UBYTE status;                      /* Status */
    UBYTE commands[HCI_COMMANDS_SIZE]; /* Supported_Commands */
} HCI_PACKED;

/* Return parameters of Read Local Supported Features. */
struct HciLocalFeatures
{
    UBYTE status;                      /* Status */
    UBYTE features[HCI_FEATURES_SIZE]; /* LMP_Features */
} HCI_PACKED;

/* Return parameters of Read Local Extended Features. */
struct HciLocalExtendedFeatures
{
    UBYTE status;                      /* Status */
    UBYTE page;                        /* Page_Number */
    UBYTE maxPage;                     /* Max_Page_Number */
    UBYTE features[HCI_FEATURES_SIZE]; /* Extended_LMP_Features */
} HCI_PACKED;

/* Return parameters of Read Buffer Size. */
struct HciBufferSize
{
    UBYTE  status;       /* Status */
    __le16 aclLength;    /* ACL_Data_Packet_Length */
    UBYTE  syncLength;   /* Synchronous_Data_Packet_Length */
    __le16 aclPackets;   /* Total_Num_ACL_Data_Packets */
    __le16 syncPackets;  /* Total_Num_Synchronous_Data_Packets */
} HCI_PACKED;

/* Return parameters of Read BD_ADDR. */
struct HciLocalAddress
{
    UBYTE status;                    /* Status */
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
} HCI_PACKED;

/* Write Scan Enable. */
enum HciScanEnable : UBYTE
{
    HCI_SCAN_NONE = 0,    /* neither */
    HCI_SCAN_INQUIRY = 1, /* inquiry scan: discoverable */
    HCI_SCAN_PAGE = 2,    /* page scan: connectable */
};

/* Write Inquiry Mode. */
enum HciInquiryMode : UBYTE
{
    HCI_INQUIRY_MODE_STANDARD = 0, /* Inquiry Result events */
    HCI_INQUIRY_MODE_RSSI = 1,     /* Inquiry Result with RSSI events */
    HCI_INQUIRY_MODE_EXTENDED = 2, /* with RSSI, or Extended Inquiry Result events */
};

/* Link policy settings. */
enum HciLinkPolicy : UWORD
{
    HCI_LINK_POLICY_ROLE_SWITCH = 0x0001, /* role switch allowed */
    HCI_LINK_POLICY_SNIFF = 0x0004,       /* sniff mode allowed */
};

/* Write Extended Inquiry Response. */
struct HciWriteExtendedInquiryResponse
{
    UBYTE fecRequired;            /* FEC_Required */
    UBYTE response[HCI_EIR_SIZE]; /* Extended_Inquiry_Response */
} HCI_PACKED;

/* Inquiry. */
struct HciInquiry
{
    UBYTE lap[HCI_LAP_SIZE]; /* LAP, least significant octet first */
    UBYTE length;            /* Inquiry_Length, in units of 1.28 s */
    UBYTE responses;         /* Num_Responses, 0 = no limit */
} HCI_PACKED;

#define HCI_LAP_GENERAL 0x9E8B33u /* the general inquiry access code's LAP */

/* Remote Name Request. */
struct HciRemoteNameRequest
{
    UBYTE  address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE  pageScanRepetition;        /* Page_Scan_Repetition_Mode */
    UBYTE  reserved;                  /* 0 */
    __le16 clockOffset;               /* Clock_Offset; bit 15 = valid */
} HCI_PACKED;

#define HCI_CLOCK_OFFSET_VALID 0x8000u /* Clock_Offset bit 15 in a command */

/* Create Connection. */
struct HciCreateConnection
{
    UBYTE  address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    __le16 packetType;                /* Packet_Type */
    UBYTE  pageScanRepetition;        /* Page_Scan_Repetition_Mode */
    UBYTE  reserved;                  /* 0 */
    __le16 clockOffset;               /* Clock_Offset; bit 15 = valid */
    UBYTE  allowRoleSwitch;           /* Allow_Role_Switch */
} HCI_PACKED;

/* Packet_Type: the basic-rate packets that may be used. The enhanced-rate
 * bits say "shall not be used" and stay clear. */
#define HCI_PACKET_TYPE_ALL 0xCC18u /* DM1 DH1 DM3 DH3 DM5 DH5 */

/* Disconnect. */
struct HciDisconnect
{
    __le16 handle; /* Connection_Handle */
    UBYTE  reason; /* Reason */
} HCI_PACKED;

/* Accept Connection Request. */
struct HciAcceptConnectionRequest
{
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE role;                      /* Role: an HciRole to take */
} HCI_PACKED;

/* Role in Accept Connection Request. */
enum HciRole : UBYTE
{
    HCI_ROLE_CENTRAL = 0,    /* become the Central: a role switch */
    HCI_ROLE_PERIPHERAL = 1, /* stay the Peripheral */
};

/* Reject Connection Request. */
struct HciRejectConnectionRequest
{
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE reason;                    /* Reason */
} HCI_PACKED;

/*
 * The inquiry result events are a count and that many responses, each:
 * BD_ADDR, Page_Scan_Repetition_Mode, reserved octets (two in Inquiry
 * Result, one in the others; old controllers send two with RSSI as well),
 * Class_Of_Device, Clock_Offset, then RSSI except in Inquiry Result, then
 * the Extended_Inquiry_Response in Extended Inquiry Result. discovery.c
 * walks them with the reader.
 */
#define HCI_INQUIRY_RESULT_SIZE 14u          /* one response of Inquiry Result, and with RSSI */
#define HCI_INQUIRY_RESULT_OLD_RSSI_SIZE 15u /* one response with RSSI from an old controller */

/* Remote Name Request Complete event. */
struct HciRemoteNameRequestComplete
{
    UBYTE status;                    /* Status */
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE name[HCI_NAME_SIZE];       /* Remote_Name, NUL-terminated when shorter */
} HCI_PACKED;

/* Connection Complete event. */
struct HciConnectionComplete
{
    UBYTE  status;                    /* Status */
    __le16 handle;                    /* Connection_Handle */
    UBYTE  address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE  linkType;                  /* Link_Type: an HciLinkType */
    UBYTE  encryption;                /* Encryption_Enabled */
} HCI_PACKED;

/* Link_Type. */
enum HciLinkType : UBYTE
{
    HCI_LINK_SCO = 0,  /* SCO connection */
    HCI_LINK_ACL = 1,  /* ACL connection */
    HCI_LINK_ESCO = 2, /* eSCO connection */
};

#define HCI_HANDLE_MASK 0x0FFFu /* the Connection_Handle in its 16 bits */
#define HCI_HANDLE_MAX 0x0EFFu  /* the highest Connection_Handle */

/* Connection Request event. */
struct HciConnectionRequest
{
    UBYTE address[HCI_ADDRESS_SIZE];     /* BD_ADDR */
    UBYTE classOfDevice[HCI_CLASS_SIZE]; /* Class_Of_Device */
    UBYTE linkType;                      /* Link_Type: an HciLinkType */
} HCI_PACKED;

/* Read Remote Extended Features. */
struct HciReadRemoteExtendedFeatures
{
    __le16 handle; /* Connection_Handle */
    UBYTE  page;   /* Page_Number */
} HCI_PACKED;

/* Read Remote Supported Features Complete event. */
struct HciRemoteFeaturesComplete
{
    UBYTE  status;                      /* Status */
    __le16 handle;                      /* Connection_Handle */
    UBYTE  features[HCI_FEATURES_SIZE]; /* LMP_Features */
} HCI_PACKED;

/* Read Remote Extended Features Complete event. */
struct HciRemoteExtendedFeaturesComplete
{
    UBYTE  status;                      /* Status */
    __le16 handle;                      /* Connection_Handle */
    UBYTE  page;                        /* Page_Number */
    UBYTE  maxPage;                     /* Max_Page_Number */
    UBYTE  features[HCI_FEATURES_SIZE]; /* Extended_LMP_Features */
} HCI_PACKED;

/* One entry of a Number Of Completed Packets event. */
struct HciCompletedPackets
{
    __le16 handle; /* Connection_Handle */
    __le16 count;  /* Num_Completed_Packets */
} HCI_PACKED;

#define HCI_KEY_SIZE 16u /* a link key, and the longest PIN code */

/* Link Key Request Reply. */
struct HciLinkKeyReply
{
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE key[HCI_KEY_SIZE];         /* Link_Key */
} HCI_PACKED;

/* PIN Code Request Reply. */
struct HciPinCodeReply
{
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE length;                    /* PIN_Code_Length, 1 to 16 */
    UBYTE pin[HCI_KEY_SIZE];         /* PIN_Code, padded with zeros */
} HCI_PACKED;

/* Set Connection Encryption. */
struct HciSetConnectionEncryption
{
    __le16 handle; /* Connection_Handle */
    UBYTE  enable; /* Encryption_Enable */
} HCI_PACKED;

/* IO Capability Request Reply, and the IO Capability Response event. */
struct HciIoCapabilityReply
{
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE ioCapability;              /* IO_Capability: an HciIoCapability */
    UBYTE oobDataPresent;            /* OOB_Data_Present */
    UBYTE requirements;              /* Authentication_Requirements: HciAuthentication flags */
} HCI_PACKED;

/* IO_Capability. */
enum HciIoCapability : UBYTE
{
    HCI_IO_DISPLAY_ONLY = 0,  /* DisplayOnly */
    HCI_IO_DISPLAY_YES_NO = 1, /* DisplayYesNo */
    HCI_IO_KEYBOARD_ONLY = 2, /* KeyboardOnly */
    HCI_IO_NONE = 3,          /* NoInputNoOutput */
};

/* Authentication_Requirements: bit 0 asks for protection against a man in the middle. */
enum HciAuthentication : UBYTE
{
    HCI_AUTHENTICATION_MITM = 0x01,      /* MITM protection required */
    HCI_AUTHENTICATION_DEDICATED = 0x02, /* dedicated bonding */
    HCI_AUTHENTICATION_GENERAL = 0x04,   /* general bonding */
};

/* User Passkey Request Reply; the User Confirmation Request and User Passkey Notification events. */
struct HciPasskeyReply
{
    UBYTE  address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    __le32 number;                    /* Numeric_Value or Passkey, 0 to 999999 */
} HCI_PACKED;

/* Return parameters of Read RSSI. */
struct HciRssi
{
    UBYTE  status; /* Status */
    __le16 handle; /* Handle */
    BYTE   rssi;   /* RSSI: dBm on an LE link; on a BR/EDR link dB above (positive) or below the golden receive range */
} HCI_PACKED;

/* Return parameters of Read Encryption Key Size. */
struct HciEncryptionKeySize
{
    UBYTE  status; /* Status */
    __le16 handle; /* Connection_Handle */
    UBYTE  size;   /* Key_Size in octets */
} HCI_PACKED;

/* Authentication Complete event. */
struct HciAuthenticationComplete
{
    UBYTE  status; /* Status */
    __le16 handle; /* Connection_Handle */
} HCI_PACKED;

/* Encryption Change event. */
struct HciEncryptionChange
{
    UBYTE  status;  /* Status */
    __le16 handle;  /* Connection_Handle */
    UBYTE  enabled; /* Encryption_Enabled */
} HCI_PACKED;

/* Link Key Notification event. */
struct HciLinkKeyNotification
{
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
    UBYTE key[HCI_KEY_SIZE];         /* Link_Key */
    UBYTE type;                      /* Key_Type: an HciKeyType */
} HCI_PACKED;

/* Key_Type. */
enum HciKeyType : UBYTE
{
    HCI_KEY_COMBINATION = 0x00,           /* Combination Key: legacy pairing */
    HCI_KEY_DEBUG = 0x03,                 /* Debug Combination Key */
    HCI_KEY_UNAUTHENTICATED_P192 = 0x04,  /* Unauthenticated Combination Key from P-192 */
    HCI_KEY_AUTHENTICATED_P192 = 0x05,    /* Authenticated Combination Key from P-192 */
    HCI_KEY_CHANGED = 0x06,               /* Changed Combination Key */
    HCI_KEY_UNAUTHENTICATED_P256 = 0x07,  /* Unauthenticated Combination Key from P-256 */
    HCI_KEY_AUTHENTICATED_P256 = 0x08,    /* Authenticated Combination Key from P-256 */
};

/* Simple Pairing Complete event. */
struct HciSimplePairingComplete
{
    UBYTE status;                    /* Status */
    UBYTE address[HCI_ADDRESS_SIZE]; /* BD_ADDR */
} HCI_PACKED;

/* Remote Host Supported Features Notification event. */
struct HciRemoteHostFeatures
{
    UBYTE address[HCI_ADDRESS_SIZE];    /* BD_ADDR */
    UBYTE features[HCI_FEATURES_SIZE];  /* Host_Supported_Features: feature page 1 */
} HCI_PACKED;

/* Disconnection Complete event. */
struct HciDisconnectionComplete
{
    UBYTE  status; /* Status */
    __le16 handle; /* Connection_Handle */
    UBYTE  reason; /* Reason */
} HCI_PACKED;

_Static_assert(sizeof(struct HciCommandHeader) == 3, "HciCommandHeader");
_Static_assert(sizeof(struct HciAclHeader) == 4, "HciAclHeader");
_Static_assert(sizeof(struct HciLinkKeyReply) == 22, "HciLinkKeyReply");
_Static_assert(sizeof(struct HciPinCodeReply) == 23, "HciPinCodeReply");
_Static_assert(sizeof(struct HciSetConnectionEncryption) == 3, "HciSetConnectionEncryption");
_Static_assert(sizeof(struct HciIoCapabilityReply) == 9, "HciIoCapabilityReply");
_Static_assert(sizeof(struct HciPasskeyReply) == 10, "HciPasskeyReply");
_Static_assert(sizeof(struct HciEncryptionKeySize) == 4, "HciEncryptionKeySize");
_Static_assert(sizeof(struct HciRssi) == 4, "HciRssi");
_Static_assert(sizeof(struct HciAuthenticationComplete) == 3, "HciAuthenticationComplete");
_Static_assert(sizeof(struct HciEncryptionChange) == 4, "HciEncryptionChange");
_Static_assert(sizeof(struct HciLinkKeyNotification) == 23, "HciLinkKeyNotification");
_Static_assert(sizeof(struct HciSimplePairingComplete) == 7, "HciSimplePairingComplete");
_Static_assert(sizeof(struct HciRemoteHostFeatures) == 14, "HciRemoteHostFeatures");
_Static_assert(sizeof(struct HciReadRemoteExtendedFeatures) == 3, "HciReadRemoteExtendedFeatures");
_Static_assert(sizeof(struct HciRemoteFeaturesComplete) == 11, "HciRemoteFeaturesComplete");
_Static_assert(sizeof(struct HciRemoteExtendedFeaturesComplete) == 13, "HciRemoteExtendedFeaturesComplete");
_Static_assert(sizeof(struct HciCompletedPackets) == 4, "HciCompletedPackets");
_Static_assert(sizeof(struct HciEventHeader) == 2, "HciEventHeader");
_Static_assert(sizeof(struct HciCommandComplete) == 3, "HciCommandComplete");
_Static_assert(sizeof(struct HciCommandStatus) == 4, "HciCommandStatus");
_Static_assert(sizeof(struct HciLocalVersion) == 9, "HciLocalVersion");
_Static_assert(sizeof(struct HciLocalCommands) == 65, "HciLocalCommands");
_Static_assert(sizeof(struct HciLocalFeatures) == 9, "HciLocalFeatures");
_Static_assert(sizeof(struct HciLocalExtendedFeatures) == 11, "HciLocalExtendedFeatures");
_Static_assert(sizeof(struct HciBufferSize) == 8, "HciBufferSize");
_Static_assert(sizeof(struct HciLocalAddress) == 7, "HciLocalAddress");
_Static_assert(sizeof(struct HciWriteExtendedInquiryResponse) == 241, "HciWriteExtendedInquiryResponse");
_Static_assert(sizeof(struct HciInquiry) == 5, "HciInquiry");
_Static_assert(sizeof(struct HciRemoteNameRequest) == 10, "HciRemoteNameRequest");
_Static_assert(sizeof(struct HciCreateConnection) == 13, "HciCreateConnection");
_Static_assert(sizeof(struct HciDisconnect) == 3, "HciDisconnect");
_Static_assert(sizeof(struct HciAcceptConnectionRequest) == 7, "HciAcceptConnectionRequest");
_Static_assert(sizeof(struct HciRejectConnectionRequest) == 7, "HciRejectConnectionRequest");
_Static_assert(sizeof(struct HciRemoteNameRequestComplete) == 255, "HciRemoteNameRequestComplete");
_Static_assert(sizeof(struct HciConnectionComplete) == 11, "HciConnectionComplete");
_Static_assert(sizeof(struct HciConnectionRequest) == 10, "HciConnectionRequest");
_Static_assert(sizeof(struct HciDisconnectionComplete) == 4, "HciDisconnectionComplete");

/*
 * LMP features: bit numbers across the pages, page * 64 + octet * 8 + bit
 * (Volume 2 Part C, 3.3).
 */
enum HciFeature : UBYTE
{
    HCI_FEATURE_ROLE_SWITCH = 5,        /* Role switch */
    HCI_FEATURE_SNIFF = 7,              /* Sniff mode */
    HCI_FEATURE_INQUIRY_RSSI = 30,      /* RSSI with inquiry results */
    HCI_FEATURE_BREDR_NOT_SUPPORTED = 37, /* BR/EDR Not Supported */
    HCI_FEATURE_LE = 38,                /* LE Supported (Controller) */
    HCI_FEATURE_EXTENDED_INQUIRY = 48,  /* Extended Inquiry Response */
    HCI_FEATURE_SIMPLE_PAIRING = 51,    /* Secure Simple Pairing (Controller Support) */
    HCI_FEATURE_NO_FLUSH = 54,          /* Non-flushable Packet Boundary Flag */
    HCI_FEATURE_EXTENDED_FEATURES = 63, /* Extended features */
    HCI_FEATURE_SIMPLE_PAIRING_HOST = 64, /* Secure Simple Pairing (Host Support), page 1 */
};

#define HCI_FEATURE_PAGES 2u /* the pages the core keeps: 0 and 1 */

/* Supported_Commands: octet * 8 + bit (Volume 4 Part E, 6.27). */
enum HciSupportedCommand : UWORD
{
    HCI_SUPPORTED_WRITE_DEFAULT_LINK_POLICY = 5 * 8 + 4, /* Write Default Link Policy Settings */
    HCI_SUPPORTED_READ_ENCRYPTION_KEY_SIZE = 20 * 8 + 4, /* Read Encryption Key Size */
};

/* Event_Mask bit numbers (Set Event Mask). */
enum HciEventMaskBit : UBYTE
{
    HCI_MASK_INQUIRY_RESULT_WITH_RSSI = 33,       /* Inquiry Result with RSSI */
    HCI_MASK_REMOTE_EXTENDED_FEATURES = 34,       /* Read Remote Extended Features Complete */
    HCI_MASK_EXTENDED_INQUIRY_RESULT = 46,        /* Extended Inquiry Result */
    HCI_MASK_ENCRYPTION_KEY_REFRESH = 47,         /* Encryption Key Refresh Complete */
    HCI_MASK_IO_CAPABILITY_REQUEST = 48,          /* IO Capability Request */
    HCI_MASK_IO_CAPABILITY_RESPONSE = 49,         /* IO Capability Response */
    HCI_MASK_USER_CONFIRMATION_REQUEST = 50,      /* User Confirmation Request */
    HCI_MASK_USER_PASSKEY_REQUEST = 51,           /* User Passkey Request */
    HCI_MASK_SIMPLE_PAIRING_COMPLETE = 53,        /* Simple Pairing Complete */
    HCI_MASK_USER_PASSKEY_NOTIFICATION = 58,      /* User Passkey Notification */
    HCI_MASK_REMOTE_HOST_FEATURES = 60,           /* Remote Host Supported Features Notification */
    HCI_MASK_LE_META = 61,                        /* LE Meta */
};

/* Extended inquiry response and advertising data types (Assigned Numbers). */
enum HciDataType : UBYTE
{
    HCI_DATA_FLAGS = 0x01,          /* Flags */
    HCI_DATA_SHORTENED_NAME = 0x08, /* Shortened Local Name */
    HCI_DATA_COMPLETE_NAME = 0x09,  /* Complete Local Name */
    HCI_DATA_APPEARANCE = 0x19,     /* Appearance */
};

#include "core/hci_le.h"

#endif /* HARALD_CORE_HCI_H */
