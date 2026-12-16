/* SPDX-License-Identifier: MPL-2.0 */
/*
 * remote_record.c - the two service records of AVRCP 8 (Tables 8.1 and 8.2)
 * that remote.h decides on, as the AttributeList of a service attribute
 * response: one data element sequence of attribute ID and value in turn, in
 * ascending order of ID. The ServiceRecordHandle is not in them: the SDP
 * server adds it.
 *
 * The elements are made here, the few the records need: a sequence with a
 * one-octet length (a record is far below 256 octets), an unsigned 16-bit
 * number, and a UUID of 16 bits.
 */

#include "audio/remote_private.h"

/* The headers of the data elements a record is made of (SDP 3.2: the type in the top five bits, the size index below). */
enum RecordElement : UBYTE
{
    RECORD_UINT16 = 0x09,   /* unsigned integer, two octets */
    RECORD_UUID16 = 0x19,   /* UUID, two octets */
    RECORD_SEQUENCE8 = 0x35, /* sequence, its length in one octet */
};

/* The attributes of a record (Assigned Numbers, SDP and AVRCP attribute IDs). */
enum RecordAttribute : UWORD
{
    RECORD_ATTRIBUTE_CLASSES = 0x0001,  /* ServiceClassIDList */
    RECORD_ATTRIBUTE_PROTOCOLS = 0x0004, /* ProtocolDescriptorList */
    RECORD_ATTRIBUTE_PROFILES = 0x0009, /* BluetoothProfileDescriptorList */
    RECORD_ATTRIBUTE_FEATURES = 0x0311, /* Supported Features */
};

/* The UUIDs of a record. */
enum RecordUuid : UWORD
{
    RECORD_UUID_L2CAP = 0x0100,      /* the L2CAP protocol */
    RECORD_UUID_AVCTP = 0x0017,      /* the AVCTP protocol */
    RECORD_UUID_TARGET = 0x110C,     /* the A/V Remote Control Target service class */
    RECORD_UUID_REMOTE = 0x110E,     /* the A/V Remote Control service class and profile */
    RECORD_UUID_CONTROLLER = 0x110F, /* the A/V Remote Control Controller service class */
};

/**
 * record_open() - Begin a sequence.
 * @writer: the writer
 *
 * Return: where its length octet is, for record_close().
 */
static ULONG record_open(struct RemoteWriter *writer)
{
    ULONG at = writer->length + 1u;

    remote_put_u8(writer, RECORD_SEQUENCE8);
    remote_put_u8(writer, 0);

    return at;
}

/**
 * record_close() - End a sequence: its length is what was written since record_open().
 * @writer: the writer
 * @at: what record_open() returned
 */
static void record_close(struct RemoteWriter *writer, ULONG at)
{
    if (!writer->failed)
    {
        writer->data[at] = (UBYTE)(writer->length - at - 1u);
    }
}

/**
 * record_uint16() - Write an unsigned 16-bit element.
 * @writer: the writer
 * @value: the number
 */
static void record_uint16(struct RemoteWriter *writer, UWORD value)
{
    remote_put_u8(writer, RECORD_UINT16);
    remote_put_be16(writer, value);
}

/**
 * record_uuid() - Write a 16-bit UUID element.
 * @writer: the writer
 * @uuid: the UUID
 */
static void record_uuid(struct RemoteWriter *writer, UWORD uuid)
{
    remote_put_u8(writer, RECORD_UUID16);
    remote_put_be16(writer, uuid);
}

/**
 * record_attribute() - Write an attribute ID.
 * @writer: the writer
 * @attribute: an enum RecordAttribute
 */
static void record_attribute(struct RemoteWriter *writer, UWORD attribute)
{
    record_uint16(writer, attribute);
}

/**
 * record_pair() - Write a sequence of a UUID and a version: a protocol of the descriptor list, or a profile.
 * @writer: the writer
 * @uuid: the UUID
 * @version: the number that goes with it
 */
static void record_pair(struct RemoteWriter *writer, UWORD uuid, UWORD version)
{
    ULONG at = record_open(writer);

    record_uuid(writer, uuid);
    record_uint16(writer, version);
    record_close(writer, at);
}

/**
 * record_protocols() - Write the ProtocolDescriptorList: L2CAP on the control PSM, AVCTP 1.4 above it.
 * @writer: the writer
 */
static void record_protocols(struct RemoteWriter *writer)
{
    record_attribute(writer, RECORD_ATTRIBUTE_PROTOCOLS);

    ULONG list = record_open(writer);

    record_pair(writer, RECORD_UUID_L2CAP, REMOTE_PSM_CONTROL);
    record_pair(writer, RECORD_UUID_AVCTP, REMOTE_VERSION_AVCTP);
    record_close(writer, list);
}

/**
 * record_make() - Write a record.
 * @buffer: where it goes
 * @capacity: its size in octets
 * @first: the first service class
 * @second: the second service class, 0 for none
 * @features: the Supported Features
 *
 * Return: the record's length in octets; 0 when it does not fit.
 */
static ULONG record_make(UBYTE *buffer, ULONG capacity, UWORD first, UWORD second, UWORD features)
{
    struct RemoteWriter writer;

    remote_writer_init(&writer, buffer, capacity);

    ULONG record = record_open(&writer);

    record_attribute(&writer, RECORD_ATTRIBUTE_CLASSES);

    ULONG classes = record_open(&writer);

    record_uuid(&writer, first);
    if (second != 0)
    {
        record_uuid(&writer, second);
    }
    record_close(&writer, classes);
    record_protocols(&writer);
    record_attribute(&writer, RECORD_ATTRIBUTE_PROFILES);

    ULONG profiles = record_open(&writer);

    record_pair(&writer, RECORD_UUID_REMOTE, REMOTE_VERSION_AVRCP);
    record_close(&writer, profiles);
    record_attribute(&writer, RECORD_ATTRIBUTE_FEATURES);
    record_uint16(&writer, features);
    record_close(&writer, record);

    return writer.failed ? 0 : writer.length;
}

/**
 * remote_record_target() - Write the service record of the target: class A/V Remote Control Target, Category 1.
 * @buffer: where the AttributeList goes
 * @capacity: its size in octets; REMOTE_RECORD_MAX is enough
 *
 * Return: its length in octets; 0 when it does not fit.
 */
ULONG remote_record_target(UBYTE *buffer, ULONG capacity)
{
    return record_make(buffer, capacity, RECORD_UUID_TARGET, 0, REMOTE_FEATURE_CATEGORY_1);
}

/**
 * remote_record_controller() - Write the service record of the controller: classes A/V Remote Control and
 * A/V Remote Control Controller, Category 2.
 * @buffer: where the AttributeList goes
 * @capacity: its size in octets; REMOTE_RECORD_MAX is enough
 *
 * Return: its length in octets; 0 when it does not fit.
 */
ULONG remote_record_controller(UBYTE *buffer, ULONG capacity)
{
    return record_make(buffer, capacity, RECORD_UUID_REMOTE, RECORD_UUID_CONTROLLER, REMOTE_FEATURE_CATEGORY_2);
}
