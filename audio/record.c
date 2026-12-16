/* SPDX-License-Identifier: MPL-2.0 */
/*
 * record.c - the service records of A2DP 5.3: the source's own, written
 * for the stack's service database, and the sink's, read for its AVDTP
 * version; and the block kept with a sink's bond, which holds that
 * version.
 *
 * The source's record (Table 5.6), as the attribute list of a Service
 * Attribute Response without the ServiceRecordHandle, which the database
 * gives: ServiceClassIDList (Audio Source), ProtocolDescriptorList (L2CAP
 * with the AVDTP PSM, AVDTP with version 1.3), BrowseGroupList (the
 * public browse root), BluetoothProfileDescriptorList (A2DP, version
 * 1.4), SupportedFeatures (player). The attributes are in ascending order
 * of their IDs, every element in its shortest form.
 *
 * The sink's AVDTP version is the parameter of the AVDTP entry of its
 * record's ProtocolDescriptorList; the first record of the answer that has
 * one gives it. A UUID is taken in any of its three sizes.
 */

#include "audio/source_private.h"
#include "core/sdp.h"

#define RECORDS_MAX 8u          /* the records of an answer that are looked at */
#define BLOCK_FORMAT 1u         /* the first octet of the block kept with a bond: its layout */
#define OCTET_BITS 8u           /* bits in an octet */
#define SIZE_INDEX_WORD 1u      /* a data element's size index: two octets */
#define SIZE_INDEX_LENGTH8 5u   /* the length follows in one octet */
#define TYPE_SHIFT 3u           /* the type sits above the size index */
#define LENGTH8_MAX 0xFFu       /* the longest sequence a one-octet length holds */
#define UUID16_SIZE 2u          /* a 16-bit UUID's octets */
#define UUID32_SIZE 4u          /* a 32-bit UUID's */
#define UUID128_SIZE 16u        /* a 128-bit UUID's */
#define AVDTP_VERSION 0x0103u   /* the AVDTP version the source implements */
#define A2DP_VERSION 0x0104u    /* the A2DP version its record gives (Table 5.6) */

/* The UUIDs of the record (Assigned Numbers 3.1 to 3.3). */
enum RecordUuid : UWORD
{
    UUID_AVDTP = 0x0019,       /* the AVDTP protocol */
    UUID_L2CAP = 0x0100,       /* the L2CAP protocol */
    UUID_BROWSE_ROOT = 0x1002, /* PublicBrowseRoot */
    UUID_A2DP = 0x110D,        /* the Advanced Audio Distribution profile */
};

/* The attributes the record has besides those core/sdp.h names. */
enum RecordAttribute : UWORD
{
    ATTRIBUTE_BROWSE_GROUPS = 0x0005,      /* BrowseGroupList */
    ATTRIBUTE_SUPPORTED_FEATURES = 0x0311, /* SupportedFeatures of A2DP */
};

/* A2DP's supported features of a source (Table 5.6). */
enum RecordFeature : UWORD
{
    FEATURE_PLAYER = 1u << 0, /* Player */
};

/* The last twelve octets of a 128-bit UUID made from a 16-bit one: the Bluetooth Base UUID's. */
static const UBYTE baseUuid[UUID128_SIZE - UUID32_SIZE] = {0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
                                                           0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};

/* The block kept with a sink's bond. */
struct RecordBlock
{
    UBYTE  format;  /* BLOCK_FORMAT */
    __be16 version; /* the sink's AVDTP version */
} __attribute__((packed));

_Static_assert(sizeof(struct RecordBlock) == AUDIO_SOURCE_BLOCK_SIZE, "RecordBlock");

/* Writing data elements into a buffer of known room. */
struct RecordWriter
{
    UBYTE *buffer;   /* where they go */
    ULONG capacity;  /* its room */
    ULONG length;    /* what is written */
    BOOL  failed;    /* something did not fit */
};

/**
 * put() - Write an octet.
 * @writer: the writer
 * @octet: the octet
 */
static void put(struct RecordWriter *writer, UBYTE octet)
{
    if (writer->length >= writer->capacity)
    {
        writer->failed = TRUE;
        return;
    }
    writer->buffer[writer->length++] = octet;
}

/**
 * put_word() - Write a 16-bit element: an unsigned integer or a UUID.
 * @writer: the writer
 * @type: SDP_UNSIGNED or SDP_UUID
 * @value: the value
 */
static void put_word(struct RecordWriter *writer, UBYTE type, UWORD value)
{
    put(writer, (UBYTE)(((ULONG)type << TYPE_SHIFT) | SIZE_INDEX_WORD));
    put(writer, (UBYTE)(value >> OCTET_BITS));
    put(writer, (UBYTE)value);
}

/**
 * open_sequence() - Begin a sequence; its length is filled in when it is closed.
 * @writer: the writer
 *
 * Return: where the length octet is.
 */
static ULONG open_sequence(struct RecordWriter *writer)
{
    put(writer, (UBYTE)(((ULONG)SDP_SEQUENCE << TYPE_SHIFT) | SIZE_INDEX_LENGTH8));
    put(writer, 0);

    return writer->length - 1;
}

/**
 * close_sequence() - End a sequence: write its length.
 * @writer: the writer
 * @at: where its length octet is
 */
static void close_sequence(struct RecordWriter *writer, ULONG at)
{
    ULONG length = writer->length - at - 1;

    if (writer->failed || length > LENGTH8_MAX)
    {
        writer->failed = TRUE;
        return;
    }
    writer->buffer[at] = (UBYTE)length;
}

/**
 * put_pair() - Write a sequence of a UUID and a 16-bit unsigned integer.
 * @writer: the writer
 * @uuid: the UUID
 * @value: the integer
 */
static void put_pair(struct RecordWriter *writer, UWORD uuid, UWORD value)
{
    ULONG at = open_sequence(writer);

    put_word(writer, SDP_UUID, uuid);
    put_word(writer, SDP_UNSIGNED, value);
    close_sequence(writer, at);
}

/**
 * put_uuid_list() - Write an attribute whose value is a sequence of one UUID.
 * @writer: the writer
 * @attribute: the attribute ID
 * @uuid: the UUID
 */
static void put_uuid_list(struct RecordWriter *writer, UWORD attribute, UWORD uuid)
{
    put_word(writer, SDP_UNSIGNED, attribute);

    ULONG at = open_sequence(writer);

    put_word(writer, SDP_UUID, uuid);
    close_sequence(writer, at);
}

/**
 * audio_source_record() - Write the source's service record as an attribute list.
 * @buffer: where it goes
 * @capacity: its room, AUDIO_SOURCE_RECORD_SIZE is enough
 *
 * One data element sequence of attribute IDs and values in turn, in
 * ascending order of the IDs, without the ServiceRecordHandle.
 *
 * Return: its length, AUDIO_SOURCE_RECORD_SIZE; 0 when it does not fit.
 */
ULONG audio_source_record(UBYTE *buffer, ULONG capacity)
{
    struct RecordWriter writer = {buffer, capacity, 0, FALSE};
    ULONG list = open_sequence(&writer);

    put_uuid_list(&writer, SDP_ATTRIBUTE_CLASS_LIST, AUDIO_SOURCE_SERVICE);
    put_word(&writer, SDP_UNSIGNED, SDP_ATTRIBUTE_PROTOCOL_LIST);

    ULONG protocols = open_sequence(&writer);

    put_pair(&writer, UUID_L2CAP, AUDIO_SOURCE_PSM);
    put_pair(&writer, UUID_AVDTP, AVDTP_VERSION);
    close_sequence(&writer, protocols);
    put_uuid_list(&writer, ATTRIBUTE_BROWSE_GROUPS, UUID_BROWSE_ROOT);
    put_word(&writer, SDP_UNSIGNED, SDP_ATTRIBUTE_PROFILE_LIST);

    ULONG profiles = open_sequence(&writer);

    put_pair(&writer, UUID_A2DP, A2DP_VERSION);
    close_sequence(&writer, profiles);
    put_word(&writer, SDP_UNSIGNED, ATTRIBUTE_SUPPORTED_FEATURES);
    put_word(&writer, SDP_UNSIGNED, FEATURE_PLAYER);
    close_sequence(&writer, list);

    return writer.failed ? 0 : writer.length;
}

/**
 * uuid_is() - Whether an element is a given 16-bit UUID, in whichever size it is written.
 * @element: the element
 * @uuid: the 16-bit UUID
 *
 * Return: TRUE when it is.
 */
static BOOL uuid_is(const struct SdpElement *element, UWORD uuid)
{
    if (element->type != SDP_UUID || sdp_number(element) != uuid)
    {
        return FALSE;
    }
    if (element->length == UUID16_SIZE || element->length == UUID32_SIZE)
    {
        return TRUE;
    }
    if (element->length != UUID128_SIZE)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < sizeof(baseUuid); index++)
    {
        if (element->value[UUID32_SIZE + index] != baseUuid[index])
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * descriptor_version() - The version a protocol descriptor gives, when it is AVDTP's.
 * @descriptor: the descriptor: a sequence of the protocol's UUID and its parameters
 *
 * Return: the version, 0 when the descriptor is another protocol's or has no 16-bit version.
 */
static UWORD descriptor_version(const struct SdpElement *descriptor)
{
    struct Reader inside;
    struct SdpElement uuid;
    struct SdpElement version;

    if (!sdp_enter(descriptor, &inside) || !sdp_element(&inside, &uuid) || !uuid_is(&uuid, UUID_AVDTP) ||
        !sdp_element(&inside, &version) || version.type != SDP_UNSIGNED || version.length != sizeof(UWORD))
    {
        return 0;
    }

    return (UWORD)sdp_number(&version);
}

/**
 * record_avdtp() - The AVDTP version a record gives.
 * @record: the record's attributes
 *
 * Return: the version, 0 when it gives none.
 */
static UWORD record_avdtp(const struct Reader *record)
{
    struct SdpElement list;
    struct Reader protocols;

    if (!sdp_attribute(record, SDP_ATTRIBUTE_PROTOCOL_LIST, &list) || !sdp_enter(&list, &protocols))
    {
        return 0;
    }
    while (reader_left(&protocols) > 0)
    {
        struct SdpElement descriptor;

        if (!sdp_element(&protocols, &descriptor))
        {
            return 0;
        }

        UWORD version = descriptor_version(&descriptor);

        if (version != 0)
        {
            return version;
        }
    }

    return 0;
}

/**
 * record_version() - The AVDTP version a sink's service records give.
 * @answer: the answer to the service query: a sequence of attribute lists
 * @length: its length
 *
 * Return: the first record's that gives one, 0 when none does.
 */
UWORD record_version(const UBYTE *answer, ULONG length)
{
    for (ULONG index = 0; index < RECORDS_MAX; index++)
    {
        struct Reader record;

        if (!sdp_record(answer, length, index, &record))
        {
            return 0;
        }

        UWORD version = record_avdtp(&record);

        if (version != 0)
        {
            return version;
        }
    }

    return 0;
}

/**
 * record_block_read() - Read the block kept with a sink's bond.
 * @block: the block
 * @length: its length
 * @version: where the sink's AVDTP version goes
 *
 * Return: FALSE for a block that is not the source's.
 */
BOOL record_block_read(const UBYTE *block, ULONG length, UWORD *version)
{
    struct RecordBlock kept;

    if (length != sizeof(kept))
    {
        return FALSE;
    }
    audio_copy((UBYTE *)&kept, block, sizeof(kept));
    *version = be16(kept.version);

    return (BOOL)(kept.format == BLOCK_FORMAT && *version != 0);
}

/**
 * record_block_write() - Make the block kept with a sink's bond.
 * @block: room for AUDIO_SOURCE_BLOCK_SIZE octets
 * @version: the sink's AVDTP version
 */
void record_block_write(UBYTE *block, UWORD version)
{
    struct RecordBlock kept = {BLOCK_FORMAT, be16(version)};

    audio_copy(block, (const UBYTE *)&kept, sizeof(kept));
}
