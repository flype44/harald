/* SPDX-License-Identifier: MPL-2.0 */
/*
 * gatt.c - an LE device: HID over GATT (HID over GATT Profile 1.2, HID
 * Service 1.1), the host as a Report Host.
 *
 * A device is discovered one GATT request at a time, each step started
 * when the one before has completed:
 *
 *     SERVICES         the first HID Service
 *     CHARACTERISTICS  its Report Map, HID Information, Protocol Mode and
 *                      Report characteristics
 *     INFORMATION      HID Information, when there is one
 *     DESCRIPTORS      each Report characteristic's descriptors: its Report
 *     REFERENCE        Reference, then read, and its configuration
 *     PROTOCOL         Protocol Mode set to Report Protocol, when it is there
 *     CONFIGURE        each Input Report's notifications switched on
 *     MAP              the Report Map, read whole, parsed and kept with the
 *                      bond with the table of reports
 *
 * Then its notifications are taken and it is ready. A device whose block
 * reads is ready at once and has its notifications switched on again in
 * the background (CHECK); the lights go to its Output Reports (LEDS)
 * whenever they change, before anything else that waits.
 *
 * A report travels as a characteristic's value: without its report ID,
 * which the characteristic's Report Reference gives. A descriptor that
 * uses no report IDs has its reports taken as ID 0, whatever the
 * reference says.
 */

#include <byteorder.h>
#include <types.h>

#include "hid/host_private.h"

#define GATT_HANDLE_FIRST 0x0001u      /* the lowest attribute handle */
#define GATT_HANDLE_LAST 0xFFFFu       /* the highest */
#define GATT_UUID16_AT 2u              /* where a 16-bit identifier sits in its UUID */
#define GATT_UUID16_SIZE 2u            /* its octets */
#define GATT_UUID_NONE 0u              /* gatt_uuid16(): a UUID that is no 16-bit identifier */
#define GATT_ATTRIBUTE_NOT_FOUND 0x0Au /* the attribute protocol's "nothing in the range" (Vol 3 Part F, 3.4.1.1) */
#define GATT_PACKED __attribute__((packed))

_Static_assert(HID_HOST_BLOCK_MAX - HID_CACHE_LE_OVERHEAD <= HID_HOST_DESCRIPTOR_MAX, "LE Report Map");
_Static_assert(HID_HOST_BLOCK_MAX <= HID_WORK_SIZE, "LE block in the work area");

/* The 16-bit identifiers the host looks for (Assigned Numbers 3.7 and 3.8). */
enum GattUuid : UWORD
{
    GATT_UUID_CONFIGURATION = 0x2902,    /* Client Characteristic Configuration */
    GATT_UUID_REPORT_REFERENCE = 0x2908, /* Report Reference */
    GATT_UUID_INFORMATION = 0x2A4A,      /* HID Information */
    GATT_UUID_REPORT_MAP = 0x2A4B,       /* Report Map */
    GATT_UUID_REPORT = 0x2A4D,           /* Report */
    GATT_UUID_PROTOCOL_MODE = 0x2A4E,    /* Protocol Mode */
};

/* Characteristic properties the host looks at (Core Volume 3 Part G, 3.3.1.1). */
enum GattProperty : UBYTE
{
    GATT_PROPERTY_COMMAND = 1u << 2, /* Write Without Response */
    GATT_PROPERTY_WRITE = 1u << 3,   /* Write */
    GATT_PROPERTY_NOTIFY = 1u << 4,  /* Notify */
};

/* Protocol Mode values (HID Service 1.1, 2.4.1.1). */
enum GattProtocolMode : UBYTE
{
    GATT_PROTOCOL_REPORT = 0x01, /* Report Protocol Mode */
};

/* Client Characteristic Configuration bits (Core Volume 3 Part G, 3.3.3.3). */
enum GattConfiguration : UWORD
{
    GATT_CONFIGURATION_NOTIFY = 1u << 0, /* notifications */
};

/* HID Information's flags (HID Service 1.1, 2.10.2). */
enum GattInformationFlag : UBYTE
{
    GATT_INFORMATION_NORMALLY_CONNECTABLE = 1u << 1, /* it advertises while bonded and not connected */
};

/* What a block kept with the bond is worth, gatt_recall(). */
enum GattRecall : UBYTE
{
    GATT_RECALL_NONE,   /* no block of this host's: the device is discovered */
    GATT_RECALL_STALE,  /* a sound block whose Report Map cannot be used: it is removed, the device discovered */
    GATT_RECALL_USABLE, /* the device is known */
};

/* HID Information's value. */
struct GattInformation
{
    __le16 hidVersion; /* bcdHID */
    UBYTE  country;    /* bCountryCode */
    UBYTE  flags;      /* enum GattInformationFlag */
} GATT_PACKED;

/* Report Reference's value. */
struct GattReference
{
    UBYTE id;   /* Report ID */
    UBYTE kind; /* Report Type: the numbers of enum HidReportKind */
} GATT_PACKED;

/* The Bluetooth base UUID; a 16-bit identifier replaces its third and fourth octets. */
static const UBYTE gattBase[HID_HOST_UUID_SIZE] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                                   0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};

static void gatt_continue(struct HidHost *host, struct HidDevice *device);
static void discover_report(struct HidHost *host, struct HidDevice *device);
static void discover_configure(struct HidHost *host, struct HidDevice *device);

/**
 * gatt_uuid16() - The 16-bit identifier of a UUID.
 * @uuid: the UUID, most significant octet first
 *
 * Return: the identifier; GATT_UUID_NONE for a UUID off the Bluetooth base.
 */
static UWORD gatt_uuid16(const UBYTE *uuid)
{
    for (ULONG index = 0; index < HID_HOST_UUID_SIZE; index++)
    {
        BOOL own = (BOOL)(index >= GATT_UUID16_AT && index < GATT_UUID16_AT + GATT_UUID16_SIZE);

        if (!own && uuid[index] != gattBase[index])
        {
            return GATT_UUID_NONE;
        }
    }

    return (UWORD)((uuid[GATT_UUID16_AT] << HID_OCTET_BITS) | uuid[GATT_UUID16_AT + 1]);
}

/**
 * gatt_within() - Whether an attribute handle lies in a device's HID Service, after its declaration.
 * @gatt: the service
 * @handle: the handle
 *
 * Return: TRUE when it does.
 */
static BOOL gatt_within(const struct HidGatt *gatt, UWORD handle)
{
    return (BOOL)(handle > gatt->first && handle <= gatt->last);
}

/**
 * gatt_report_id() - The ID a report characteristic's values are read and built with.
 * @device: the device, its descriptor parsed
 * @report: the characteristic
 *
 * Return: its Report Reference's ID; 0 when the descriptor uses no report IDs.
 */
static UBYTE gatt_report_id(const struct HidDevice *device, const struct HidGattReport *report)
{
    return device->parsed.usesReportIds ? report->id : 0;
}

/**
 * gatt_write_kind() - How a characteristic is written, by its properties.
 * @properties: its characteristic properties
 * @kind: where the enum HidHostGattKind goes
 *
 * Write Without Response is taken when it is allowed: it is the profile's
 * Data Output, and nothing waits for it.
 *
 * Return: FALSE when the characteristic cannot be written.
 */
static BOOL gatt_write_kind(UBYTE properties, UBYTE *kind)
{
    if ((properties & GATT_PROPERTY_COMMAND) != 0)
    {
        *kind = HID_HOST_GATT_COMMAND;
        return TRUE;
    }
    *kind = HID_HOST_GATT_WRITE;

    return (BOOL)((properties & GATT_PROPERTY_WRITE) != 0);
}

/**
 * gatt_ask() - Make a request of a device's attribute server.
 * @host: the host
 * @device: the device, with no request under way
 * @step: what the request is for: an enum HidGattStep
 * @request: the request
 *
 * Return: FALSE when the platform could not ask.
 */
static BOOL gatt_ask(struct HidHost *host, struct HidDevice *device, UBYTE step,
                     const struct HidHostGattRequest *request)
{
    ULONG number = host->ops->gatt(host->context, device->id, request);

    if (number == HID_HOST_REQUEST_NONE)
    {
        return FALSE;
    }
    device->gatt.request = number;
    device->gatt.step = step;

    return TRUE;
}

/**
 * gatt_search() - Look for services, characteristics or descriptors in a range of handles.
 * @host: the host
 * @device: the device
 * @step: an enum HidGattStep
 * @kind: HID_HOST_GATT_SERVICES (of the HID Service), _CHARACTERISTICS or _DESCRIPTORS
 * @first: the range's first handle
 * @last: its last
 *
 * Return: FALSE when the platform could not ask.
 */
static BOOL gatt_search(struct HidHost *host, struct HidDevice *device, UBYTE step, UBYTE kind, UWORD first,
                        UWORD last)
{
    struct HidHostGattRequest request = {NULL, 0, first, last, HID_HOST_LE_SERVICE, kind};

    return gatt_ask(host, device, step, &request);
}

/**
 * gatt_read() - Read an attribute's whole value.
 * @host: the host
 * @device: the device
 * @step: an enum HidGattStep
 * @handle: the attribute
 *
 * Return: FALSE when the platform could not ask.
 */
static BOOL gatt_read(struct HidHost *host, struct HidDevice *device, UBYTE step, UWORD handle)
{
    struct HidHostGattRequest request = {NULL, 0, handle, handle, 0, HID_HOST_GATT_READ};

    return gatt_ask(host, device, step, &request);
}

/**
 * gatt_write() - Write an attribute.
 * @host: the host
 * @device: the device
 * @step: an enum HidGattStep
 * @kind: HID_HOST_GATT_WRITE or HID_HOST_GATT_COMMAND
 * @handle: the attribute
 * @data: the value
 * @length: its length in octets
 *
 * Return: FALSE when the platform could not ask.
 */
static BOOL gatt_write(struct HidHost *host, struct HidDevice *device, UBYTE step, UBYTE kind, UWORD handle,
                       const UBYTE *data, ULONG length)
{
    struct HidHostGattRequest request = {data, length, handle, handle, 0, kind};

    return gatt_ask(host, device, step, &request);
}

/**
 * gatt_notifying() - Whether a report characteristic is an Input Report whose notifications can be switched on.
 * @report: the characteristic
 *
 * Return: TRUE for an Input Report with a configuration descriptor and the Notify property.
 */
static BOOL gatt_notifying(const struct HidGattReport *report)
{
    return (BOOL)(report->kind == HID_REPORT_INPUT && report->configuration != 0 &&
                  (report->properties & GATT_PROPERTY_NOTIFY) != 0);
}

/**
 * gatt_configure() - Switch an Input Report's notifications on.
 * @host: the host
 * @device: the device
 * @step: HID_GATT_CONFIGURE or HID_GATT_CHECK
 * @report: the report, gatt_notifying()
 *
 * Return: FALSE when the platform could not ask.
 */
static BOOL gatt_configure(struct HidHost *host, struct HidDevice *device, UBYTE step,
                           const struct HidGattReport *report)
{
    __le16 value = le16(GATT_CONFIGURATION_NOTIFY);

    return gatt_write(host, device, step, HID_HOST_GATT_WRITE, report->configuration, (const UBYTE *)&value,
                      (ULONG)sizeof(value));
}

/**
 * gatt_require() - Refuse a device whose next discovery step could not be asked for.
 * @host: the host
 * @device: the device
 * @asked: whether it was asked for
 */
static void gatt_require(struct HidHost *host, struct HidDevice *device, BOOL asked)
{
    if (!asked)
    {
        hid_device_refuse(host, device);
    }
}

/**
 * gatt_led_report() - Send the lights to one report characteristic, if it is an Output Report that has some.
 * @host: the host
 * @device: the device, running, with no request under way
 * @report: the characteristic
 *
 * The report is built whole, as it is transferred, and sent without its ID.
 *
 * Return: TRUE when a request went out.
 */
static BOOL gatt_led_report(struct HidHost *host, struct HidDevice *device, const struct HidGattReport *report)
{
    UBYTE buffer[HID_OUTPUT_MAX];
    UBYTE kind;

    if (report->kind != HID_REPORT_OUTPUT || !gatt_write_kind(report->properties, &kind))
    {
        return FALSE;
    }

    const struct HidReport *described = hid_find_report(&device->parsed, HID_REPORT_OUTPUT,
                                                        gatt_report_id(device, report));
    ULONG size = described != NULL ? hid_output_leds(&device->parsed, described, host->leds, buffer, HID_OUTPUT_MAX)
                                   : 0;
    ULONG prefix = hid_report_prefix(&device->parsed);

    return (BOOL)(size > prefix &&
                  gatt_write(host, device, HID_GATT_LEDS, kind, report->value, buffer + prefix, size - prefix));
}

/**
 * gatt_send_leds() - Send the lights to the next Output Report that has some.
 * @host: the host
 * @device: the device, running, with no request under way
 *
 * When every one has had them, nothing waits for the lights any more.
 */
static void gatt_send_leds(struct HidHost *host, struct HidDevice *device)
{
    struct HidGatt *gatt = &device->gatt;

    while (gatt->nextLed < gatt->reportCount)
    {
        if (gatt_led_report(host, device, &gatt->reports[gatt->nextLed++]))
        {
            return;
        }
    }
    device->ledsPending = FALSE;
}

/**
 * gatt_send_check() - Switch the next Input Report's notifications on again, for a device started from its block.
 * @host: the host
 * @device: the device, running, with no request under way
 *
 * A report the platform cannot ask for is passed over; after the last, the check is done.
 */
static void gatt_send_check(struct HidHost *host, struct HidDevice *device)
{
    struct HidGatt *gatt = &device->gatt;

    for (; gatt->cursor < gatt->reportCount; gatt->cursor++)
    {
        const struct HidGattReport *report = &gatt->reports[gatt->cursor];

        if (gatt_notifying(report) && gatt_configure(host, device, HID_GATT_CHECK, report))
        {
            return;
        }
    }
    gatt->checking = FALSE;
}

/**
 * gatt_continue() - Send what waits for a running device: the check first, then the lights.
 * @host: the host
 * @device: the device
 *
 * The lights go out without an answer. A request sent right behind such
 * a write was seen refused by a keyboard ("value not allowed"), so the
 * requests go first.
 */
static void gatt_continue(struct HidHost *host, struct HidDevice *device)
{
    if (!device->running || device->gatt.request != HID_HOST_REQUEST_NONE)
    {
        return;
    }
    if (device->gatt.checking)
    {
        gatt_send_check(host, device);
    }
    if (device->ledsPending && device->gatt.request == HID_HOST_REQUEST_NONE)
    {
        gatt_send_leds(host, device);
    }
}

/**
 * gatt_start() - A device's reports are understood: take its notifications, and it is ready.
 * @host: the host
 * @device: the device, its descriptor parsed and its reports known
 *
 * The lights it should show go out at once.
 */
static void gatt_start(struct HidHost *host, struct HidDevice *device)
{
    host->ops->subscribe(host->context, device->id, device->gatt.first, device->gatt.last);
    device->gatt.subscribed = TRUE;
    device->known = TRUE;
    device->running = TRUE;
    host->ops->notify(host->context, device->id, HID_HOST_NOTICE_READY);
    hid_gatt_leds(host, device);
}

/**
 * gatt_discover() - Discover a device's HID Service from its start.
 * @host: the host
 * @device: the device, not running
 *
 * The notifications it is taken from stay taken: they are ignored until
 * it is ready again.
 */
static void gatt_discover(struct HidHost *host, struct HidDevice *device)
{
    BOOL subscribed = device->gatt.subscribed;

    hid_clear(&device->gatt, (ULONG)sizeof(device->gatt));
    device->gatt.subscribed = subscribed;
    device->known = FALSE;
    device->ledsPending = FALSE;
    hid_clear(&device->attributes, (ULONG)sizeof(device->attributes));
    device->attributes.flags = HID_HOST_FLAG_LE;
    device->attributes.parserVersion = HID_PARSER_VERSION_DEFAULT;
    gatt_require(host, device,
                 gatt_search(host, device, HID_GATT_SERVICES, HID_HOST_GATT_SERVICES, GATT_HANDLE_FIRST,
                             GATT_HANDLE_LAST));
}

/**
 * gatt_rediscover() - A device started from its block answered with an error: the block is stale.
 * @host: the host
 * @device: the device
 *
 * Everything it holds is released, the block removed, and the device
 * discovered again, this time without a block to doubt.
 */
static void gatt_rediscover(struct HidHost *host, struct HidDevice *device)
{
    hid_session_end(host, device);
    host->ops->store(host->context, device->id, host->work, 0);
    gatt_discover(host, device);
}

/**
 * gatt_service_usable() - Whether a service found is a HID Service with a range of handles.
 * @service: the service
 *
 * Return: TRUE when it is.
 */
static BOOL gatt_service_usable(const struct HidHostGattService *service)
{
    return (BOOL)(gatt_uuid16(service->uuid) == HID_HOST_LE_SERVICE && service->first != 0 &&
                  service->last >= service->first);
}

/**
 * took_services() - The device's HID Services are found: the first is the one.
 * @host: the host
 * @device: the device
 * @data: struct HidHostGattService each; NULL when none was found
 * @length: their length in octets
 */
static void took_services(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    const struct HidHostGattService *services = (const struct HidHostGattService *)data;
    const struct HidHostGattService *chosen = NULL;
    ULONG count = length / (ULONG)sizeof(*services);

    for (ULONG index = 0; index < count; index++)
    {
        if (gatt_service_usable(&services[index]) && (chosen == NULL || services[index].first < chosen->first))
        {
            chosen = &services[index];
        }
    }
    if (chosen == NULL)
    {
        hid_device_refuse(host, device);
        return;
    }
    device->gatt.first = chosen->first;
    device->gatt.last = chosen->last;
    gatt_require(host, device,
                 gatt_search(host, device, HID_GATT_CHARACTERISTICS, HID_HOST_GATT_CHARACTERISTICS,
                             device->gatt.first, device->gatt.last));
}

/**
 * gatt_note() - Note a characteristic of the HID Service that the host uses.
 * @gatt: the service
 * @found: the characteristic
 *
 * The first of each kind is taken; one whose value lies outside the
 * service is no characteristic of it.
 *
 * Return: FALSE when it is a Report characteristic beyond HID_HOST_LE_REPORTS.
 */
static BOOL gatt_note(struct HidGatt *gatt, const struct HidHostGattCharacteristic *found)
{
    UWORD *handle = NULL;

    if (!gatt_within(gatt, found->value))
    {
        return TRUE;
    }
    switch (gatt_uuid16(found->uuid))
    {
    case GATT_UUID_REPORT_MAP:
        handle = &gatt->map;
        break;
    case GATT_UUID_INFORMATION:
        handle = &gatt->information;
        break;
    case GATT_UUID_PROTOCOL_MODE:
        handle = &gatt->protocol;
        gatt->protocolProperties = gatt->protocol == 0 ? found->properties : gatt->protocolProperties;
        break;
    case GATT_UUID_REPORT:
        if (gatt->reportCount == HID_HOST_LE_REPORTS)
        {
            return FALSE;
        }
        gatt->reports[gatt->reportCount].value = found->value;
        gatt->reports[gatt->reportCount++].properties = found->properties;
        break;
    default:
        break;
    }
    if (handle != NULL && *handle == 0)
    {
        *handle = found->value;
    }

    return TRUE;
}

/**
 * gatt_definition_end() - The last handle of a characteristic's definition.
 * @gatt: the service
 * @found: all its characteristics
 * @count: how many
 * @value: the characteristic's value handle
 *
 * Return: the handle before the next characteristic's declaration, or the service's last.
 */
static UWORD gatt_definition_end(const struct HidGatt *gatt, const struct HidHostGattCharacteristic *found,
                                 ULONG count, UWORD value)
{
    UWORD end = gatt->last;

    for (ULONG index = 0; index < count; index++)
    {
        if (found[index].handle > value && found[index].handle - 1 < end)
        {
            end = (UWORD)(found[index].handle - 1);
        }
    }

    return end;
}

/**
 * discover_information() - Read HID Information when the service has it; go on to the reports.
 * @host: the host
 * @device: the device
 */
static void discover_information(struct HidHost *host, struct HidDevice *device)
{
    if (device->gatt.information != 0)
    {
        gatt_require(host, device, gatt_read(host, device, HID_GATT_INFORMATION, device->gatt.information));
        return;
    }
    device->gatt.cursor = 0;
    discover_report(host, device);
}

/**
 * took_characteristics() - The HID Service's characteristics are found.
 * @host: the host
 * @device: the device
 * @data: struct HidHostGattCharacteristic each; NULL when none was found
 * @length: their length in octets
 *
 * A service without a Report Map, or with more Report characteristics
 * than the host keeps, cannot be used.
 */
static void took_characteristics(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    const struct HidHostGattCharacteristic *found = (const struct HidHostGattCharacteristic *)data;
    struct HidGatt *gatt = &device->gatt;
    ULONG count = length / (ULONG)sizeof(*found);

    for (ULONG index = 0; index < count; index++)
    {
        if (!gatt_note(gatt, &found[index]))
        {
            hid_device_refuse(host, device);
            return;
        }
    }
    if (gatt->map == 0)
    {
        hid_device_refuse(host, device);
        return;
    }
    for (ULONG index = 0; index < gatt->reportCount; index++)
    {
        gatt->reports[index].end = gatt_definition_end(gatt, found, count, gatt->reports[index].value);
    }
    discover_information(host, device);
}

/**
 * took_information() - HID Information is read.
 * @host: the host
 * @device: the device
 * @data: its value
 * @length: its length in octets; a shorter value than the service's says nothing
 */
static void took_information(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    if (length >= sizeof(struct GattInformation))
    {
        const struct GattInformation *information = (const struct GattInformation *)data;

        device->attributes.parserVersion = le16(information->hidVersion);
        device->attributes.country = information->country;
        if ((information->flags & GATT_INFORMATION_NORMALLY_CONNECTABLE) != 0)
        {
            device->attributes.flags |= HID_HOST_FLAG_NORMALLY_CONNECTABLE;
        }
    }
    device->gatt.cursor = 0;
    discover_report(host, device);
}

/**
 * gatt_compact() - Keep the report characteristics the host uses: the Input and Output Reports.
 * @gatt: the service, its reports' references read
 */
static void gatt_compact(struct HidGatt *gatt)
{
    UBYTE kept = 0;

    for (ULONG index = 0; index < gatt->reportCount; index++)
    {
        struct HidGattReport report = gatt->reports[index];

        if (report.kind == HID_REPORT_INPUT || report.kind == HID_REPORT_OUTPUT)
        {
            report.reference = 0;
            report.end = 0;
            gatt->reports[kept++] = report;
        }
    }
    gatt->reportCount = kept;
}

/**
 * discover_protocol() - Set Report Protocol when the service has Protocol Mode; the device is ready then.
 * @host: the host
 * @device: the device, its descriptor parsed
 *
 * The device should be in Report Protocol already: every connection
 * starts in it. Saying so costs one write without an answer; it is the
 * last step, as no request is to follow such a write closely
 * (gatt_continue()).
 */
static void discover_protocol(struct HidHost *host, struct HidDevice *device)
{
    static const UBYTE report = GATT_PROTOCOL_REPORT;
    UBYTE kind;

    if (device->gatt.protocol != 0 && gatt_write_kind(device->gatt.protocolProperties, &kind))
    {
        gatt_require(host, device,
                     gatt_write(host, device, HID_GATT_PROTOCOL, kind, device->gatt.protocol, &report, sizeof(report)));
        return;
    }
    gatt_start(host, device);
}

/**
 * discover_report() - Look for the descriptors of the next Report characteristic that can have some.
 * @host: the host
 * @device: the device, the cursor at the report to look at first
 *
 * After the last, the reports the host has no use for are let go.
 */
static void discover_report(struct HidHost *host, struct HidDevice *device)
{
    struct HidGatt *gatt = &device->gatt;

    for (; gatt->cursor < gatt->reportCount; gatt->cursor++)
    {
        const struct HidGattReport *report = &gatt->reports[gatt->cursor];

        if (report->value < report->end)
        {
            gatt_require(host, device,
                         gatt_search(host, device, HID_GATT_DESCRIPTORS, HID_HOST_GATT_DESCRIPTORS,
                                     (UWORD)(report->value + 1), report->end));
            return;
        }
    }
    gatt_compact(gatt);
    gatt->cursor = 0;
    discover_configure(host, device);
}

/**
 * took_descriptors() - A Report characteristic's descriptors are found.
 * @host: the host
 * @device: the device
 * @data: struct HidHostGattDescriptor each; NULL when none was found
 * @length: their length in octets
 *
 * Its Report Reference is read; without one, the report is not used.
 */
static void took_descriptors(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    const struct HidHostGattDescriptor *found = (const struct HidHostGattDescriptor *)data;
    struct HidGattReport *report = &device->gatt.reports[device->gatt.cursor];
    ULONG count = length / (ULONG)sizeof(*found);

    for (ULONG index = 0; index < count; index++)
    {
        UWORD uuid = gatt_uuid16(found[index].uuid);

        if (uuid == GATT_UUID_CONFIGURATION && report->configuration == 0)
        {
            report->configuration = found[index].handle;
        }
        else if (uuid == GATT_UUID_REPORT_REFERENCE && report->reference == 0)
        {
            report->reference = found[index].handle;
        }
    }
    if (report->reference != 0)
    {
        gatt_require(host, device, gatt_read(host, device, HID_GATT_REFERENCE, report->reference));
        return;
    }
    device->gatt.cursor++;
    discover_report(host, device);
}

/**
 * took_reference() - A Report characteristic's Report Reference is read.
 * @host: the host
 * @device: the device
 * @data: its value
 * @length: its length in octets; a shorter value than the service's leaves the report unused
 */
static void took_reference(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    struct HidGattReport *report = &device->gatt.reports[device->gatt.cursor];

    if (length >= sizeof(struct GattReference))
    {
        const struct GattReference *reference = (const struct GattReference *)data;

        report->id = reference->id;
        report->kind = reference->kind;
    }
    device->gatt.cursor++;
    discover_report(host, device);
}

/**
 * took_protocol() - Report Protocol is set: the device is ready.
 * @host: the host
 * @device: the device
 * @data: nothing
 * @length: 0
 */
static void took_protocol(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    (void)data;
    (void)length;
    gatt_start(host, device);
}

/**
 * discover_configure() - Switch the next Input Report's notifications on; after the last, read the Report Map.
 * @host: the host
 * @device: the device, the cursor at the report to look at first
 */
static void discover_configure(struct HidHost *host, struct HidDevice *device)
{
    struct HidGatt *gatt = &device->gatt;

    for (; gatt->cursor < gatt->reportCount; gatt->cursor++)
    {
        if (gatt_notifying(&gatt->reports[gatt->cursor]))
        {
            gatt_require(host, device, gatt_configure(host, device, HID_GATT_CONFIGURE, &gatt->reports[gatt->cursor]));
            return;
        }
    }
    gatt_require(host, device, gatt_read(host, device, HID_GATT_MAP, gatt->map));
}

/**
 * took_configure() - An Input Report's notifications are on: the next one.
 * @host: the host
 * @device: the device
 * @data: nothing
 * @length: 0
 */
static void took_configure(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    (void)data;
    (void)length;
    device->gatt.cursor++;
    discover_configure(host, device);
}

/**
 * took_map() - The Report Map is read: parse it, keep it with the bond, and set Report Protocol.
 * @host: the host
 * @device: the device
 * @data: the Report Map
 * @length: its length in octets
 *
 * The map is mended and parsed where the block is made. One that is
 * empty, does not parse, needs more than the host's tables or does not
 * fit the block with the reports refuses the device.
 */
static void took_map(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    const struct HidGatt *gatt = &device->gatt;
    ULONG room = HID_HOST_BLOCK_MAX - HID_CACHE_LE_OVERHEAD - gatt->reportCount * HID_CACHE_LE_ENTRY;

    if (length == 0 || length > room)
    {
        hid_device_refuse(host, device);
        return;
    }

    UBYTE *map = hid_cache_le_start(host->work, &device->attributes, gatt, length);

    hid_copy(map, data, length);
    hid_record_mend(map, length);
    if (!hid_device_parse(device, map, length))
    {
        hid_device_refuse(host, device);
        return;
    }
    host->ops->store(host->context, device->id, host->work, hid_cache_le_finish(host->work, gatt, length));
    discover_protocol(host, device);
}

/**
 * took_check() - A cached device's Input Report has its notifications on again: the next one.
 * @host: the host
 * @device: the device
 * @data: nothing
 * @length: 0
 */
static void took_check(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    (void)data;
    (void)length;
    device->gatt.cursor++;
    gatt_continue(host, device);
}

/**
 * took_written() - The lights went out, or nothing was under way: send what waits.
 * @host: the host
 * @device: the device
 * @data: nothing
 * @length: 0
 */
static void took_written(struct HidHost *host, struct HidDevice *device, const UBYTE *data, ULONG length)
{
    (void)data;
    (void)length;
    gatt_continue(host, device);
}

/* What follows the completion of each step's request. */
static void (*const gattTook[HID_GATT_STEPS])(struct HidHost *host, struct HidDevice *device, const UBYTE *data,
                                               ULONG length) = {
    [HID_GATT_IDLE] = took_written,
    [HID_GATT_SERVICES] = took_services,
    [HID_GATT_CHARACTERISTICS] = took_characteristics,
    [HID_GATT_INFORMATION] = took_information,
    [HID_GATT_DESCRIPTORS] = took_descriptors,
    [HID_GATT_REFERENCE] = took_reference,
    [HID_GATT_PROTOCOL] = took_protocol,
    [HID_GATT_CONFIGURE] = took_configure,
    [HID_GATT_MAP] = took_map,
    [HID_GATT_CHECK] = took_check,
    [HID_GATT_LEDS] = took_written,
};

/**
 * gatt_found_nothing() - Whether an error answer is a search that found nothing.
 * @step: the request's step
 * @status: how it ended
 * @code: the attribute protocol's error code
 *
 * Return: TRUE for "attribute not found" to a search.
 */
static BOOL gatt_found_nothing(UBYTE step, UBYTE status, UBYTE code)
{
    BOOL search = (BOOL)(step == HID_GATT_SERVICES || step == HID_GATT_CHARACTERISTICS || step == HID_GATT_DESCRIPTORS);

    return (BOOL)(search && status == HID_HOST_GATT_ERROR && code == GATT_ATTRIBUTE_NOT_FOUND);
}

/**
 * gatt_failed() - A device's request did not succeed.
 * @host: the host
 * @device: the device
 * @step: what the request was for
 * @status: how it ended: an enum HidHostGattStatus other than HID_HOST_GATT_OK
 * @code: the attribute protocol's error code, with HID_HOST_GATT_ERROR
 *
 * A lost link is the device gone. A running device's request that failed
 * is passed over, unless the device answered with an error while running
 * on its block: the block is stale. A discovery step that failed refuses
 * the device.
 */
static void gatt_failed(struct HidHost *host, struct HidDevice *device, UBYTE step, UBYTE status, UBYTE code)
{
    BOOL running = (BOOL)(step == HID_GATT_CHECK || step == HID_GATT_LEDS);

    if (status == HID_HOST_GATT_LINK_LOST)
    {
        hid_host_gone(host, device->id);
    }
    else if (running && status == HID_HOST_GATT_ERROR && device->gatt.cached)
    {
        gatt_rediscover(host, device);
    }
    else if (running || gatt_found_nothing(step, status, code))
    {
        gattTook[step](host, device, NULL, 0);
    }
    else
    {
        hid_device_refuse(host, device);
    }
}

/**
 * gatt_owner() - Find the device a request was made of.
 * @host: the host
 * @request: the request's number
 *
 * Return: the device, NULL when no device has that request under way.
 */
static struct HidDevice *gatt_owner(struct HidHost *host, ULONG request)
{
    for (ULONG slot = 0; slot < HID_HOST_DEVICES; slot++)
    {
        struct HidDevice *device = &host->devices[slot];

        if (device->used && device->le && device->gatt.request == request)
        {
            return device;
        }
    }

    return NULL;
}

/**
 * hid_host_gatt_done() - A GATT request ended.
 * @host: the host
 * @request: its number, as struct HidHostOps.gatt returned it; one the host did not make is ignored
 * @status: how it ended: an enum HidHostGattStatus
 * @code: the attribute protocol's error code, with HID_HOST_GATT_ERROR
 * @data: the result with HID_HOST_GATT_OK: an array of struct HidHostGattService, HidHostGattCharacteristic or
 *        HidHostGattDescriptor for a search, the value for a read; the platform's again when this returns
 * @length: its length in octets
 */
void hid_host_gatt_done(struct HidHost *host, ULONG request, UBYTE status, UBYTE code, const UBYTE *data,
                        ULONG length)
{
    struct HidDevice *device = request != HID_HOST_REQUEST_NONE ? gatt_owner(host, request) : NULL;

    if (device == NULL)
    {
        return;
    }

    UBYTE step = device->gatt.step < HID_GATT_STEPS ? device->gatt.step : HID_GATT_IDLE;

    device->gatt.request = HID_HOST_REQUEST_NONE;
    device->gatt.step = HID_GATT_IDLE;
    if (status == HID_HOST_GATT_OK)
    {
        gattTook[step](host, device, data, length);
    }
    else
    {
        gatt_failed(host, device, step, status, code);
    }
}

/**
 * gatt_recall() - Make a device known from the block kept with its bond.
 * @device: the device
 * @block: the block, possibly none
 * @length: its length in octets
 *
 * Return: an enum GattRecall.
 */
static UBYTE gatt_recall(struct HidDevice *device, const UBYTE *block, ULONG length)
{
    const UBYTE *map;
    ULONG size;

    if (block == NULL || !hid_cache_le_read(block, length, &device->attributes, &device->gatt, &map, &size))
    {
        return GATT_RECALL_NONE;
    }
    device->attributes.flags |= HID_HOST_FLAG_LE;

    return hid_device_parse(device, map, size) ? GATT_RECALL_USABLE : GATT_RECALL_STALE;
}

/**
 * hid_host_gatt_present() - A paired LE device with the HID Service is connected.
 * @host: the host
 * @device: the platform's name for the device
 * @block: the block kept with its bond under HID_HOST_LE_SERVICE, NULL for none
 * @length: the block's length in octets
 *
 * A device known from its block is ready at once; any other is
 * discovered. Told of a device it knows already, the host does nothing.
 * A ninth device is refused.
 */
void hid_host_gatt_present(struct HidHost *host, ULONG device, const UBYTE *block, ULONG length)
{
    struct HidDevice *found = hid_device_find(host, device);

    if (found != NULL)
    {
        return;
    }
    found = hid_device_new(host, device);
    if (found == NULL)
    {
        host->ops->notify(host->context, device, HID_HOST_NOTICE_REFUSED);
        return;
    }
    found->le = TRUE;

    UBYTE recalled = gatt_recall(found, block, length);

    if (recalled == GATT_RECALL_USABLE)
    {
        found->gatt.cached = TRUE;
        found->gatt.checking = TRUE;
        gatt_start(host, found);
        return;
    }
    if (recalled == GATT_RECALL_STALE)
    {
        host->ops->store(host->context, device, host->work, 0);
    }
    gatt_discover(host, found);
}

/**
 * gatt_input() - The report characteristic of an Input Report with a value handle.
 * @gatt: the service
 * @handle: the value handle
 *
 * Return: the report, NULL when no Input Report has that handle.
 */
static const struct HidGattReport *gatt_input(const struct HidGatt *gatt, UWORD handle)
{
    for (ULONG index = 0; index < gatt->reportCount; index++)
    {
        if (gatt->reports[index].value == handle && gatt->reports[index].kind == HID_REPORT_INPUT)
        {
            return &gatt->reports[index];
        }
    }

    return NULL;
}

/**
 * hid_host_gatt_value() - An LE device sent a value on its own: a notification.
 * @host: the host
 * @device: the device
 * @handle: the attribute it came from
 * @data: the value; the platform's again when this returns
 * @length: its length in octets
 *
 * The value of an Input Report is taken as that report, its ID from the
 * characteristic's Report Reference. A value that comes before the device
 * is ready, or from another attribute, is dropped.
 */
void hid_host_gatt_value(struct HidHost *host, ULONG device, UWORD handle, const UBYTE *data, ULONG length)
{
    struct HidDevice *found = hid_device_find(host, device);
    const struct HidGattReport *report = found != NULL && found->le && found->running
                                             ? gatt_input(&found->gatt, handle)
                                             : NULL;

    if (report != NULL)
    {
        hid_input_report(host, found, gatt_report_id(found, report), data, length);
    }
}

/**
 * hid_gatt_leds() - Send a running LE device the lights that are wanted.
 * @host: the host
 * @device: the device
 *
 * Each of its Output Reports that has a lock-key light is written, one
 * request after the other; a change while they go out starts them again.
 */
void hid_gatt_leds(struct HidHost *host, struct HidDevice *device)
{
    if (!device->running)
    {
        return;
    }
    device->ledsPending = TRUE;
    device->gatt.nextLed = 0;
    gatt_continue(host, device);
}

/**
 * hid_gatt_close() - Let an LE device go: its notifications are no longer taken.
 * @host: the host
 * @device: the device
 *
 * A request under way is forgotten: its completion is ignored.
 */
void hid_gatt_close(struct HidHost *host, struct HidDevice *device)
{
    if (device->gatt.subscribed)
    {
        host->ops->subscribe(host->context, device->id, 0, 0);
        device->gatt.subscribed = FALSE;
    }
    device->gatt.request = HID_HOST_REQUEST_NONE;
    device->gatt.step = HID_GATT_IDLE;
}
