/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ag_record.c - the service records of the Hands-Free Profile (HFP 6.3):
 * ours, the Audio Gateway's (Table 6.5), written for the stack's service
 * database, and the hands-free device's, read for its RFCOMM server
 * channel.
 *
 * Ours, as the attribute list of a Service Attribute Response without the
 * ServiceRecordHandle (the database adds it), in ascending order of IDs:
 * ServiceClassIDList (AG Hands-Free, Generic Audio), ProtocolDescriptorList
 * (L2CAP, RFCOMM with our server channel), BluetoothProfileDescriptorList
 * (Hands-Free, AG_VERSION), Network (0: no call to reject),
 * SupportedFeatures (none of bits 0 to 4 of +BRSF). No ServiceName.
 *
 * The device's channel is the parameter of the RFCOMM entry of its
 * record's ProtocolDescriptorList; the first record of the answer that has
 * one gives it.
 */

#include "core/sdp.h"
#include "hfp/ag_private.h"

#define RECORDS_MAX 8u          /* the records of an answer that are looked at */
#define LENGTH8_MAX 0xFFu       /* the longest sequence a one-octet length holds */
#define UUID16_SIZE 2u          /* a 16-bit UUID's octets */
#define UUID32_SIZE 4u          /* a 32-bit UUID's */
#define OCTET_BITS 8u           /* bits in an octet */

/* The headers of the data elements the record is made of (SDP 3.2: the type above the size index). */
enum AgElement : UBYTE
{
    ELEMENT_UINT8 = (SDP_UNSIGNED << SDP_TYPE_SHIFT) | SDP_SIZE_1,   /* unsigned integer, one octet */
    ELEMENT_UINT16 = (SDP_UNSIGNED << SDP_TYPE_SHIFT) | SDP_SIZE_2,  /* unsigned integer, two octets */
    ELEMENT_UUID16 = (SDP_UUID << SDP_TYPE_SHIFT) | SDP_SIZE_2,      /* UUID, two octets */
    ELEMENT_SEQUENCE = (SDP_SEQUENCE << SDP_TYPE_SHIFT) | SDP_SIZE_IN_8, /* sequence, its length in one octet */
};

/* The attributes of the record besides those core/sdp.h names (HFP Table 6.5, Assigned Numbers 5.1.15). */
enum AgAttribute : UWORD
{
    ATTRIBUTE_NETWORK = 0x0301,  /* Network */
    ATTRIBUTE_FEATURES = 0x0311, /* SupportedFeatures */
};

/* The protocols' UUIDs (Assigned Numbers). */
enum AgProtocol : UWORD
{
    PROTOCOL_RFCOMM = 0x0003, /* RFCOMM */
    PROTOCOL_L2CAP = 0x0100,  /* L2CAP */
};

#define AG_NETWORK 0x00u        /* Network: no ability to reject a call */
#define AG_SDP_FEATURES 0x0000u /* SupportedFeatures: none */

/* A record being written: it stops at the end of its buffer. */
struct AgWriter
{
    UBYTE *data;     /* the buffer */
    ULONG capacity;  /* its size */
    ULONG length;    /* octets written */
    BOOL  failed;    /* a write went past the end */
};

/**
 * put() - Write one octet.
 * @writer: the writer
 * @octet: the octet
 */
static void put(struct AgWriter *writer, UBYTE octet)
{
    if (writer->length == writer->capacity)
    {
        writer->failed = TRUE;
        return;
    }
    writer->data[writer->length++] = octet;
}

/**
 * put_word() - Write a two-octet element: an unsigned number or a UUID.
 * @writer: the writer
 * @header: its header, enum AgElement
 * @value: its value
 */
static void put_word(struct AgWriter *writer, UBYTE header, UWORD value)
{
    put(writer, header);
    put(writer, (UBYTE)(value >> OCTET_BITS));
    put(writer, (UBYTE)value);
}

/**
 * open_sequence() - Begin a sequence.
 * @writer: the writer
 *
 * Return: where its length octet is, for close_sequence().
 */
static ULONG open_sequence(struct AgWriter *writer)
{
    ULONG at = writer->length + 1u;

    put(writer, ELEMENT_SEQUENCE);
    put(writer, 0);

    return at;
}

/**
 * close_sequence() - End a sequence: its length is what was written since open_sequence().
 * @writer: the writer
 * @at: what open_sequence() returned
 */
static void close_sequence(struct AgWriter *writer, ULONG at)
{
    ULONG length = writer->length - at - 1u;

    if (writer->failed || length > LENGTH8_MAX)
    {
        writer->failed = TRUE;
        return;
    }
    writer->data[at] = (UBYTE)length;
}

/**
 * put_protocols() - Write the ProtocolDescriptorList: L2CAP, then RFCOMM with the server channel.
 * @writer: the writer
 * @server: the server channel
 */
static void put_protocols(struct AgWriter *writer, UBYTE server)
{
    put_word(writer, ELEMENT_UINT16, SDP_ATTRIBUTE_PROTOCOL_LIST);

    ULONG list = open_sequence(writer);
    ULONG l2cap = open_sequence(writer);

    put_word(writer, ELEMENT_UUID16, PROTOCOL_L2CAP);
    close_sequence(writer, l2cap);

    ULONG rfcomm = open_sequence(writer);

    put_word(writer, ELEMENT_UUID16, PROTOCOL_RFCOMM);
    put(writer, ELEMENT_UINT8);
    put(writer, server);
    close_sequence(writer, rfcomm);
    close_sequence(writer, list);
}

/**
 * ag_record() - Write the gateway's service record.
 * @buffer: where the attribute list goes
 * @capacity: its size in octets; AG_RECORD_MAX is enough
 * @server: our RFCOMM server channel
 *
 * Return: its length in octets; 0 when it does not fit.
 */
ULONG ag_record(UBYTE *buffer, ULONG capacity, UBYTE server)
{
    struct AgWriter writer = {.data = buffer, .capacity = capacity, .length = 0, .failed = FALSE};
    ULONG record = open_sequence(&writer);

    put_word(&writer, ELEMENT_UINT16, SDP_ATTRIBUTE_CLASS_LIST);

    ULONG classes = open_sequence(&writer);

    put_word(&writer, ELEMENT_UUID16, AG_UUID_GATEWAY);
    put_word(&writer, ELEMENT_UUID16, AG_UUID_GENERIC_AUDIO);
    close_sequence(&writer, classes);
    put_protocols(&writer, server);
    put_word(&writer, ELEMENT_UINT16, SDP_ATTRIBUTE_PROFILE_LIST);

    ULONG profiles = open_sequence(&writer);
    ULONG profile = open_sequence(&writer);

    put_word(&writer, ELEMENT_UUID16, AG_UUID_HANDS_FREE);
    put_word(&writer, ELEMENT_UINT16, AG_VERSION);
    close_sequence(&writer, profile);
    close_sequence(&writer, profiles);
    put_word(&writer, ELEMENT_UINT16, ATTRIBUTE_NETWORK);
    put(&writer, ELEMENT_UINT8);
    put(&writer, AG_NETWORK);
    put_word(&writer, ELEMENT_UINT16, ATTRIBUTE_FEATURES);
    put_word(&writer, ELEMENT_UINT16, AG_SDP_FEATURES);
    close_sequence(&writer, record);

    return writer.failed ? 0 : writer.length;
}

/**
 * descriptor_channel() - The server channel a protocol descriptor gives, when it is RFCOMM's.
 * @descriptor: the descriptor: a sequence of the protocol's UUID and its parameters
 *
 * Return: the channel, 0 when the descriptor is another protocol's or has no one-octet channel.
 */
static UBYTE descriptor_channel(const struct SdpElement *descriptor)
{
    struct Reader inside;
    struct SdpElement uuid;
    struct SdpElement channel;

    if (!sdp_enter(descriptor, &inside) || !sdp_element(&inside, &uuid) || uuid.type != SDP_UUID ||
        (uuid.length != UUID16_SIZE && uuid.length != UUID32_SIZE) || sdp_number(&uuid) != PROTOCOL_RFCOMM ||
        !sdp_element(&inside, &channel) || channel.type != SDP_UNSIGNED || channel.length != sizeof(UBYTE))
    {
        return 0;
    }

    return (UBYTE)sdp_number(&channel);
}

/**
 * record_channel() - The RFCOMM server channel a record gives.
 * @record: the record's attributes
 *
 * Return: the channel, 0 when it gives none.
 */
static UBYTE record_channel(const struct Reader *record)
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

        UBYTE channel = descriptor_channel(&descriptor);

        if (channel != 0)
        {
            return channel;
        }
    }

    return 0;
}

/**
 * ag_record_channel() - The RFCOMM server channel of a hands-free device's service records.
 * @answer: the answer to the service query: a sequence of attribute lists
 * @length: its length
 *
 * Return: the first record's that gives one, 0 when none does.
 */
UBYTE ag_record_channel(const UBYTE *answer, ULONG length)
{
    for (ULONG index = 0; index < RECORDS_MAX; index++)
    {
        struct Reader record;

        if (!sdp_record(answer, length, index, &record))
        {
            return 0;
        }

        UBYTE channel = record_channel(&record);

        if (channel != 0)
        {
            return channel;
        }
    }

    return 0;
}
