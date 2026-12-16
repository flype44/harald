/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bonds.c - the bond file's format: a table of bonds to a file image and back.
 */

#include "core/reader.h"
#include "library/bonds.h"

#define BONDS_VERSION 1u           /* the format's version */
#define BONDS_HEADER_SIZE 8u       /* the mark, the version, the record count */
#define BONDS_CHECKSUM_SIZE 4u     /* the checksum at the end */
#define FIELD_HEADER_SIZE 3u       /* a field's tag and length */
#define RECORD_HEADER_SIZE 2u      /* a record's length */
#define ADLER_MODULUS 65521u       /* the Adler-32 checksum's modulus */
#define ADLER_SHIFT 16u            /* where its second sum sits */
#define OCTET_BITS 8u              /* bits in an octet */
#define SERVICE_FIELD_SIZE 3u      /* a service field: the UUID and whether it is there */
#define TAG_SIZE 2u                /* a 16-bit number: a UUID, a data field's tag */
#define LE_FIELD_SIZE (3u + TAG_SIZE + CORE_RANDOM_SIZE + CORE_KEY_SIZE + TAG_SIZE) /* the LE field */
#define LE_STORED_FLAGS (CORE_BOND_IDENTITY | CORE_BOND_AUTHENTICATED | CORE_BOND_REFUSED) /* the bond flags that are kept */

static const UBYTE bondsMark[] = {'H', 'B', 'N', 'D'};

static UBYTE *bonds_put16(UBYTE *at, ULONG value);

/**
 * bonds_checksum() - The Adler-32 checksum of a file image.
 * @data: the octets
 * @length: how many
 *
 * Return: the checksum.
 */
static ULONG bonds_checksum(const UBYTE *data, ULONG length)
{
    ULONG low = 1;
    ULONG high = 0;

    for (ULONG index = 0; index < length; index++)
    {
        low = (low + data[index]) % ADLER_MODULUS;
        high = (high + low) % ADLER_MODULUS;
    }

    return (high << ADLER_SHIFT) | low;
}

/**
 * bonds_name_length() - The length of a bond's name.
 * @bond: the bond
 *
 * Return: the length in octets, without the NUL.
 */
static ULONG bonds_name_length(const struct Bond *bond)
{
    ULONG length = 0;

    while (length < BOND_NAME_SIZE - 1 && bond->name[length] != '\0')
    {
        length++;
    }

    return length;
}

/**
 * bonds_record_size() - The size of a bond's record, without its length field.
 * @bond: the bond
 *
 * Return: the size in octets.
 */
static ULONG bonds_record_size(const struct Bond *bond)
{
    ULONG size = 7 * FIELD_HEADER_SIZE + CORE_ADDRESS_SIZE + CORE_KEY_SIZE + 1 + 1 + CORE_ADDRESS_SIZE +
                 bonds_name_length(bond) + CORE_CLASS_SIZE;

    size += bond->key.kind != CORE_ADDRESS_CLASSIC ? FIELD_HEADER_SIZE + LE_FIELD_SIZE : 0;
    for (ULONG index = 0; index < BOND_SERVICES_MAX; index++)
    {
        size += bond->services[index].used ? FIELD_HEADER_SIZE + SERVICE_FIELD_SIZE : 0;
    }
    for (ULONG index = 0; index < BOND_DATA_MAX; index++)
    {
        size += bond->data[index].length != 0 ? FIELD_HEADER_SIZE + TAG_SIZE + bond->data[index].length : 0;
    }

    return size;
}

/**
 * bonds_service() - Find what a bond remembers of a service.
 * @bond: the bond
 * @uuid: the service's 16-bit UUID
 * @make: take a free slot for it when there is none
 *
 * Return: the slot, NULL when there is none and none was made.
 */
struct BondService *bonds_service(struct Bond *bond, UWORD uuid, BOOL make)
{
    struct BondService *free = NULL;

    for (ULONG index = 0; index < BOND_SERVICES_MAX; index++)
    {
        struct BondService *service = &bond->services[index];

        if (service->used && service->uuid == uuid)
        {
            return service;
        }
        if (!service->used && free == NULL)
        {
            free = service;
        }
    }
    if (make && free != NULL)
    {
        free->uuid = uuid;
        free->present = FALSE;
        free->used = TRUE;
        return free;
    }

    return NULL;
}

/**
 * bonds_data() - Find the data a service keeps with a bond.
 * @bond: the bond
 * @tag: the data's tag
 * @make: take a free slot for it when there is none; its length is the caller's to set
 *
 * Return: the slot, NULL when there is none and none was made.
 */
struct BondData *bonds_data(struct Bond *bond, UWORD tag, BOOL make)
{
    struct BondData *free = NULL;

    for (ULONG index = 0; index < BOND_DATA_MAX; index++)
    {
        struct BondData *data = &bond->data[index];

        if (data->length != 0 && data->tag == tag)
        {
            return data;
        }
        if (data->length == 0 && free == NULL)
        {
            free = data;
        }
    }
    if (make && free != NULL)
    {
        free->tag = tag;
        return free;
    }

    return NULL;
}

/**
 * bonds_put_le() - Write the LE field of an LE device's bond.
 * @at: where to
 * @bond: the bond
 *
 * Return: where the next octet goes.
 */
static UBYTE *bonds_put_le(UBYTE *at, const struct Bond *bond)
{
    if (bond->key.kind == CORE_ADDRESS_CLASSIC)
    {
        return at;
    }
    *at++ = BOND_FIELD_LE;
    at = bonds_put16(at, LE_FIELD_SIZE);
    *at++ = bond->key.kind;
    *at++ = (UBYTE)(bond->key.flags & LE_STORED_FLAGS);
    *at++ = bond->key.keySize;
    at = bonds_put16(at, bond->key.diversifier);
    for (ULONG index = 0; index < CORE_RANDOM_SIZE; index++)
    {
        *at++ = bond->key.random[index];
    }
    for (ULONG index = 0; index < CORE_KEY_SIZE; index++)
    {
        *at++ = bond->key.identity[index];
    }

    return bonds_put16(at, bond->appearance);
}

/**
 * bonds_put_extras() - Write a bond's LE, service and data fields.
 * @at: where to
 * @bond: the bond
 *
 * Return: where the next octet goes.
 */
static UBYTE *bonds_put_extras(UBYTE *at, const struct Bond *bond)
{
    at = bonds_put_le(at, bond);
    for (ULONG index = 0; index < BOND_SERVICES_MAX; index++)
    {
        const struct BondService *service = &bond->services[index];

        if (service->used)
        {
            *at++ = BOND_FIELD_SERVICE;
            at = bonds_put16(at, SERVICE_FIELD_SIZE);
            at = bonds_put16(at, service->uuid);
            *at++ = service->present ? 1 : 0;
        }
    }
    for (ULONG index = 0; index < BOND_DATA_MAX; index++)
    {
        const struct BondData *data = &bond->data[index];

        if (data->length != 0)
        {
            *at++ = BOND_FIELD_DATA;
            at = bonds_put16(at, TAG_SIZE + data->length);
            at = bonds_put16(at, data->tag);
            for (ULONG octet = 0; octet < data->length; octet++)
            {
                *at++ = data->octets[octet];
            }
        }
    }

    return at;
}

/**
 * bonds_size() - The size of the file image of a table of bonds.
 * @bonds: the table
 * @count: its slots
 *
 * Return: the size in octets.
 */
ULONG bonds_size(const struct Bond *bonds, ULONG count)
{
    ULONG size = BONDS_HEADER_SIZE + BONDS_CHECKSUM_SIZE;

    for (ULONG index = 0; index < count; index++)
    {
        if (bonds[index].used)
        {
            size += RECORD_HEADER_SIZE + bonds_record_size(&bonds[index]);
        }
    }

    return size;
}

/**
 * bonds_put16() - Write a 16-bit number.
 * @at: where to
 * @value: the number
 *
 * Return: where the next octet goes.
 */
static UBYTE *bonds_put16(UBYTE *at, ULONG value)
{
    at[0] = (UBYTE)(value >> OCTET_BITS);
    at[1] = (UBYTE)value;

    return at + TAG_SIZE;
}

/**
 * bonds_put_field() - Write one field.
 * @at: where to
 * @tag: an enum BondField
 * @value: its value
 * @length: the value's length in octets
 *
 * Return: where the next octet goes.
 */
static UBYTE *bonds_put_field(UBYTE *at, UBYTE tag, CONST_APTR value, ULONG length)
{
    const UBYTE *octets = value;

    *at++ = tag;
    at = bonds_put16(at, length);
    for (ULONG index = 0; index < length; index++)
    {
        *at++ = octets[index];
    }

    return at;
}

/**
 * bonds_encode() - Make the file image of a table of bonds.
 * @bonds: the table
 * @count: its slots
 * @file: where the image goes
 * @size: how much fits there
 *
 * Return: the image's length, 0 when it does not fit.
 */
ULONG bonds_encode(const struct Bond *bonds, ULONG count, UBYTE *file, ULONG size)
{
    ULONG total = bonds_size(bonds, count);
    UBYTE *at = file;
    ULONG records = 0;

    if (total > size)
    {
        return 0;
    }
    for (ULONG index = 0; index < sizeof(bondsMark); index++)
    {
        *at++ = bondsMark[index];
    }
    at = bonds_put16(at, BONDS_VERSION);
    at = bonds_put16(at, 0);
    for (ULONG index = 0; index < count; index++)
    {
        const struct Bond *bond = &bonds[index];

        if (bond->used)
        {
            at = bonds_put16(at, bonds_record_size(bond));
            at = bonds_put_field(at, BOND_FIELD_ADDRESS, bond->key.address.octets, CORE_ADDRESS_SIZE);
            at = bonds_put_field(at, BOND_FIELD_KEY, bond->key.key, CORE_KEY_SIZE);
            at = bonds_put_field(at, BOND_FIELD_KEY_TYPE, &bond->key.keyType, 1);
            at = bonds_put_field(at, BOND_FIELD_PIN_LENGTH, &bond->key.pinLength, 1);
            at = bonds_put_field(at, BOND_FIELD_ADAPTER, bond->adapter.octets, CORE_ADDRESS_SIZE);
            at = bonds_put_field(at, BOND_FIELD_NAME, bond->name, bonds_name_length(bond));
            at = bonds_put_field(at, BOND_FIELD_CLASS, bond->classOfDevice, CORE_CLASS_SIZE);
            at = bonds_put_extras(at, bond);
            records++;
        }
    }
    (void)bonds_put16(file + sizeof(bondsMark) + sizeof(UWORD), records);

    ULONG checksum = bonds_checksum(file, (ULONG)(at - file));

    at = bonds_put16(at, checksum >> (2 * OCTET_BITS));
    (void)bonds_put16(at, checksum);

    return total;
}

/**
 * bonds_copy() - Copy a field's value into a bond, when it has the size the bond's member has.
 * @to: the member
 * @size: its size
 * @field: the field's value
 *
 * Return: FALSE for a value of another size.
 */
static BOOL bonds_copy(APTR to, ULONG size, const struct Reader *field)
{
    UBYTE *octets = to;

    if (field->length != size)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < size; index++)
    {
        octets[index] = field->data[index];
    }

    return TRUE;
}

/**
 * bonds_take_name() - Take a name field into a bond.
 * @bond: the bond
 * @field: the name, not terminated
 *
 * The name is terminated here, so a second name field in one record
 * replaces the first whole.
 *
 * Return: FALSE for a name that does not fit.
 */
static BOOL bonds_take_name(struct Bond *bond, const struct Reader *field)
{
    if (field->length >= BOND_NAME_SIZE || !bonds_copy(bond->name, field->length, field))
    {
        return FALSE;
    }
    bond->name[field->length] = '\0';

    return TRUE;
}

/**
 * bonds_take_service() - Take a service field into a bond.
 * @bond: the bond
 * @field: the UUID and whether the device has the service
 *
 * Return: FALSE for a field of the wrong size, or one more than a bond holds.
 */
static BOOL bonds_take_service(struct Bond *bond, const struct Reader *field)
{
    if (field->length != SERVICE_FIELD_SIZE)
    {
        return FALSE;
    }

    UWORD uuid = (UWORD)((field->data[0] << OCTET_BITS) | field->data[1]);
    struct BondService *service = bonds_service(bond, uuid, TRUE);

    if (service == NULL)
    {
        return FALSE;
    }
    service->present = (BOOL)(field->data[TAG_SIZE] != 0);

    return TRUE;
}

/**
 * bonds_take_data() - Take a data field into a bond.
 * @bond: the bond
 * @field: the tag and the data
 *
 * Return: FALSE for a field without data or with too much, or one more than a bond holds.
 */
static BOOL bonds_take_data(struct Bond *bond, const struct Reader *field)
{
    if (field->length <= TAG_SIZE || field->length > TAG_SIZE + BOND_DATA_SIZE)
    {
        return FALSE;
    }

    UWORD tag = (UWORD)((field->data[0] << OCTET_BITS) | field->data[1]);
    struct BondData *data = bonds_data(bond, tag, TRUE);

    if (data == NULL)
    {
        return FALSE;
    }
    data->length = (UWORD)(field->length - TAG_SIZE);
    for (ULONG index = 0; index < data->length; index++)
    {
        data->octets[index] = field->data[TAG_SIZE + index];
    }

    return TRUE;
}

/**
 * bonds_take_le() - Take the LE field into a bond.
 * @bond: the bond
 * @field: the field
 *
 * Return: FALSE for a field of the wrong size, or a kind of address that is no LE one.
 */
static BOOL bonds_take_le(struct Bond *bond, const struct Reader *field)
{
    struct Reader reader = *field;

    if (field->length != LE_FIELD_SIZE)
    {
        return FALSE;
    }
    bond->key.kind = reader_u8(&reader);
    bond->key.flags = (UBYTE)(reader_u8(&reader) & LE_STORED_FLAGS);
    bond->key.keySize = reader_u8(&reader);
    bond->key.diversifier = reader_be16(&reader);
    for (ULONG index = 0; index < CORE_RANDOM_SIZE; index++)
    {
        bond->key.random[index] = reader_u8(&reader);
    }
    for (ULONG index = 0; index < CORE_KEY_SIZE; index++)
    {
        bond->key.identity[index] = reader_u8(&reader);
    }
    bond->appearance = reader_be16(&reader);

    return (BOOL)(bond->key.kind == CORE_ADDRESS_LE_PUBLIC || bond->key.kind == CORE_ADDRESS_LE_RANDOM);
}

/**
 * bonds_take_shaped() - Take one of the fields that are more than a run of octets into a bond.
 * @bond: the bond
 * @tag: the field's tag
 * @field: its value
 *
 * Return: FALSE for a known field that does not read; TRUE for one this version does not know.
 */
static BOOL bonds_take_shaped(struct Bond *bond, UBYTE tag, const struct Reader *field)
{
    switch (tag)
    {
    case BOND_FIELD_NAME:
        return bonds_take_name(bond, field);
    case BOND_FIELD_SERVICE:
        return bonds_take_service(bond, field);
    case BOND_FIELD_DATA:
        return bonds_take_data(bond, field);
    case BOND_FIELD_LE:
        return bonds_take_le(bond, field);
    default:
        return TRUE;
    }
}

/**
 * bonds_take_field() - Take one field of a record into a bond.
 * @bond: the bond
 * @tag: the field's tag
 * @field: its value
 *
 * A field this version does not know is passed over.
 *
 * Return: FALSE for a known field of the wrong size.
 */
static BOOL bonds_take_field(struct Bond *bond, UBYTE tag, const struct Reader *field)
{
    switch (tag)
    {
    case BOND_FIELD_ADDRESS:
        return bonds_copy(bond->key.address.octets, CORE_ADDRESS_SIZE, field);
    case BOND_FIELD_KEY:
        return bonds_copy(bond->key.key, CORE_KEY_SIZE, field);
    case BOND_FIELD_KEY_TYPE:
        return bonds_copy(&bond->key.keyType, 1, field);
    case BOND_FIELD_PIN_LENGTH:
        return bonds_copy(&bond->key.pinLength, 1, field);
    case BOND_FIELD_ADAPTER:
        return bonds_copy(bond->adapter.octets, CORE_ADDRESS_SIZE, field);
    case BOND_FIELD_CLASS:
        return bonds_copy(bond->classOfDevice, CORE_CLASS_SIZE, field);
    default:
        return bonds_take_shaped(bond, tag, field);
    }
}

/**
 * bonds_take_record() - Read one record into a bond.
 * @record: the record's fields
 * @bond: the bond, cleared; NULL to only check the record
 *
 * A record must have an address and a key.
 *
 * Return: FALSE for a record that does not hold together.
 */
static BOOL bonds_take_record(struct Reader *record, struct Bond *bond)
{
    struct Bond scratch = {0};
    struct Bond *to = bond != NULL ? bond : &scratch;
    BOOL address = FALSE;
    BOOL key = FALSE;

    while (reader_left(record) > 0)
    {
        UBYTE tag = reader_u8(record);
        struct Reader field;

        reader_sub(record, &field, reader_be16(record));
        if (reader_failed(record) || !bonds_take_field(to, tag, &field))
        {
            return FALSE;
        }
        address = (BOOL)(address || tag == BOND_FIELD_ADDRESS);
        key = (BOOL)(key || tag == BOND_FIELD_KEY);
    }
    to->used = TRUE;

    return (BOOL)(address && key);
}

/**
 * bonds_walk() - Walk the records of a file image, checking them or taking them.
 * @file: the image, its checksum verified
 * @length: its length without the checksum
 * @bonds: the table to fill, or NULL to only check
 * @count: its slots
 *
 * Return: FALSE for an image that does not hold together, or has more records than the table has slots.
 */
static BOOL bonds_walk(const UBYTE *file, ULONG length, struct Bond *bonds, ULONG count)
{
    struct Reader reader;

    reader_init(&reader, file, length);
    reader_skip(&reader, sizeof(bondsMark));

    ULONG version = reader_be16(&reader);
    ULONG records = reader_be16(&reader);

    if (reader_failed(&reader) || version != BONDS_VERSION || records > count)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < records; index++)
    {
        struct Reader record;

        reader_sub(&reader, &record, reader_be16(&reader));
        if (reader_failed(&reader) || !bonds_take_record(&record, bonds != NULL ? &bonds[index] : NULL))
        {
            return FALSE;
        }
    }

    return (BOOL)(reader_left(&reader) == 0);
}

/**
 * bonds_decode() - Read a file image into a table of bonds.
 * @file: the image
 * @length: its length in octets
 * @bonds: the table; replaced only when the whole image is good
 * @count: its slots
 *
 * Return: FALSE for an image with the wrong mark, version or checksum, or
 * one that does not hold together; the table is then as it was.
 */
BOOL bonds_decode(const UBYTE *file, ULONG length, struct Bond *bonds, ULONG count)
{
    if (length < BONDS_HEADER_SIZE + BONDS_CHECKSUM_SIZE)
    {
        return FALSE;
    }

    ULONG body = length - BONDS_CHECKSUM_SIZE;
    ULONG stored = 0;

    for (ULONG index = 0; index < BONDS_CHECKSUM_SIZE; index++)
    {
        stored = (stored << OCTET_BITS) | file[body + index];
    }
    for (ULONG index = 0; index < sizeof(bondsMark); index++)
    {
        if (file[index] != bondsMark[index])
        {
            return FALSE;
        }
    }
    if (stored != bonds_checksum(file, body) || !bonds_walk(file, body, NULL, count))
    {
        return FALSE;
    }
    for (ULONG index = 0; index < count; index++)
    {
        UBYTE *octets = (UBYTE *)&bonds[index];

        for (ULONG octet = 0; octet < sizeof(bonds[index]); octet++)
        {
            octets[octet] = 0;
        }
    }

    return bonds_walk(file, body, bonds, count);
}
