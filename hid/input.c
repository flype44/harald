/* SPDX-License-Identifier: MPL-2.0 */
/*
 * input.c - input reports into events, and the report that sets a
 * keyboard's lights. Nothing here knows how a report travels: a report is
 * its ID and its data.
 *
 * A report is read in two steps. First every field of it is looked at and
 * what it says is gathered: which keys and buttons the report can speak
 * of at all (it covers them), which of those are down, and how far the
 * pointer and the wheels moved. Then that is compared with what the
 * device holds down, and the changes go out: key-ups, then key-downs,
 * then the buttons, then one motion. Among the key-ups the modifiers go
 * last and among the key-downs first, so that a key that arrives in one
 * report with its Shift is never seen without it.
 *
 * - A key or button the report covers and does not name is up. One it
 *   does not cover keeps its state: keyboards send their keys in several
 *   reports (a key array, a bitmap, a consumer report).
 * - An array of keys that holds the rollover error (Keyboard page, usage
 *   1) says nothing: its keys stay as they were. The modifiers of the same
 *   report are a field of their own and count.
 * - A report shorter than its descriptor says is read as far as it goes
 *   and the rest taken as zero; what is too long is not looked at
 *   (docs/device-behaviour/hid.md, 3.6 and 6.4: devices send both).
 * - A value outside its field's logical extents is no value when the
 *   field has a null state, and the nearest extent when not; a field
 *   whose extents are equal declares none and is taken as it is.
 * - Buttons and axes count only inside a Mouse or Pointer application
 *   collection; keys and consumer keys count anywhere.
 */

#include "hid/host_private.h"

#define INPUT_ELEMENTS_MAX 512u /* the elements of one field that are looked at */
#define MOTION_MAX 0x7FFF       /* the furthest one report moves anything */
#define VOLUME_TAPS_MAX 8u      /* the most volume steps taken from one report */

/* Consumer page usages that are not keys (HID Usage Tables 1.5, 15). */
enum InputConsumerUsage : UWORD
{
    INPUT_CONSUMER_VOLUME = 0x00E0, /* a volume control; relative: so many steps up or down */
};

/* What one report says. */
struct InputScan
{
    UBYTE keysCovered[HID_KEY_OCTETS];       /* the keys the report can speak of */
    UBYTE keysDown[HID_KEY_OCTETS];          /* those that are down */
    UWORD consumer[HID_HOST_CONSUMER_KEYS];  /* the consumer keys that are down */
    ULONG consumerCount;                     /* how many */
    ULONG buttonsCovered;                    /* the buttons the report can speak of */
    ULONG buttonsDown;                       /* those that are down */
    LONG  dx;                                /* pointer movement to the right */
    LONG  dy;                                /* towards the user */
    LONG  wheel;                             /* wheel movement away from the user */
    LONG  pan;                               /* horizontal wheel movement to the right */
    LONG  volume;                            /* volume steps, up when positive */
};

/**
 * bitmap_set() - Set or clear one bit of a bitmap of keys.
 * @bitmap: the bitmap
 * @bit: the bit, below HID_KEY_COUNT
 * @on: its new value
 */
static void bitmap_set(UBYTE *bitmap, ULONG bit, BOOL on)
{
    UBYTE mask = (UBYTE)(1u << (bit % HID_OCTET_BITS));

    if (on)
    {
        bitmap[bit / HID_OCTET_BITS] |= mask;
    }
    else
    {
        bitmap[bit / HID_OCTET_BITS] &= (UBYTE)~mask;
    }
}

/**
 * bitmap_test() - Read one bit of a bitmap of keys.
 * @bitmap: the bitmap
 * @bit: the bit, below HID_KEY_COUNT
 *
 * Return: TRUE when it is set.
 */
static BOOL bitmap_test(const UBYTE *bitmap, ULONG bit)
{
    return (BOOL)(((ULONG)bitmap[bit / HID_OCTET_BITS] >> (bit % HID_OCTET_BITS)) & 1u);
}

/**
 * motion_limit() - Keep a movement within what one report may move.
 * @value: the movement
 *
 * Return: the movement, at most MOTION_MAX either way.
 */
static LONG motion_limit(LONG value)
{
    if (value > MOTION_MAX)
    {
        return MOTION_MAX;
    }

    return value < -MOTION_MAX ? -MOTION_MAX : value;
}

/**
 * motion_add() - Add a movement to what a report moved so far.
 * @total: the sum, within MOTION_MAX
 * @value: what to add; anything
 */
static void motion_add(LONG *total, LONG value)
{
    *total = motion_limit(*total + motion_limit(value));
}

/**
 * input_is_key() - Whether a usage is a key that is followed.
 * @usage: the usage
 *
 * The first four usages of the Keyboard page are no keys: none, and three errors.
 *
 * Return: TRUE for a key of the Keyboard page below HID_KEY_COUNT.
 */
static BOOL input_is_key(ULONG usage)
{
    return (BOOL)(HID_USAGE_PAGE(usage) == HID_PAGE_KEYBOARD && HID_USAGE_ID(usage) >= HID_KEY_A &&
                  HID_USAGE_ID(usage) < HID_KEY_COUNT);
}

/**
 * input_button() - The mask of a mouse button.
 * @usage: the usage
 *
 * Return: the button's bit; 0 for a usage that is no button of the first HID_HOST_BUTTONS.
 */
static ULONG input_button(ULONG usage)
{
    ULONG number = HID_USAGE_ID(usage);

    if (HID_USAGE_PAGE(usage) != HID_PAGE_BUTTON || number < HID_BUTTON_1 || number > HID_HOST_BUTTONS)
    {
        return 0;
    }

    return (ULONG)1 << (number - HID_BUTTON_1);
}

/**
 * input_wanted() - Whether a usage counts where it stands.
 * @usage: the usage
 * @mouse: its field is inside a Mouse or Pointer application collection
 *
 * Return: FALSE for a button or an axis of something that is no mouse.
 */
static BOOL input_wanted(ULONG usage, BOOL mouse)
{
    UWORD page = HID_USAGE_PAGE(usage);

    return (BOOL)(mouse || (page != HID_PAGE_BUTTON && page != HID_PAGE_GENERIC_DESKTOP));
}

/**
 * input_is_mouse() - Whether a field belongs to a mouse.
 * @parsed: the descriptor
 * @field: the field
 *
 * Return: TRUE when its application collection is a Mouse or a Pointer.
 */
static BOOL input_is_mouse(const struct HidDescriptor *parsed, const struct HidField *field)
{
    const struct HidCollection *application = hid_field_application(parsed, field);

    return (BOOL)(application != NULL &&
                  (application->usage == HID_USAGE(HID_PAGE_GENERIC_DESKTOP, HID_DESKTOP_MOUSE) ||
                   application->usage == HID_USAGE(HID_PAGE_GENERIC_DESKTOP, HID_DESKTOP_POINTER)));
}

/**
 * input_nearest() - The logical extent nearest to a value outside them.
 * @field: the field
 * @value: the value, outside the extents
 *
 * Return: the minimum or the maximum.
 */
static LONG input_nearest(const struct HidField *field, LONG value)
{
    BOOL below = field->logicalMinimum < 0 ? value < field->logicalMinimum
                                           : (ULONG)value < (ULONG)field->logicalMinimum;

    return below ? field->logicalMinimum : field->logicalMaximum;
}

/**
 * input_value() - Read one element of a variable field.
 * @field: the field
 * @element: which element
 * @data: the report's data
 * @length: its length in octets
 *
 * Return: the value; 0 for an element the report is too short for, and for no value.
 */
static LONG input_value(const struct HidField *field, ULONG element, const UBYTE *data, ULONG length)
{
    LONG value;

    if (!hid_get_value(field, element, data, length, &value))
    {
        return 0;
    }
    if (field->logicalMinimum == field->logicalMaximum || hid_in_range(field, value))
    {
        return value;
    }

    return (field->flags & HID_FIELD_NULL_STATE) != 0 ? 0 : input_nearest(field, value);
}

/**
 * scan_consumer() - Note a consumer key that is down.
 * @scan: what the report says
 * @usage: the key's usage ID; 0 is none
 *
 * A key beyond HID_HOST_CONSUMER_KEYS is not noted.
 */
static void scan_consumer(struct InputScan *scan, UWORD usage)
{
    if (usage == 0)
    {
        return;
    }
    for (ULONG index = 0; index < scan->consumerCount; index++)
    {
        if (scan->consumer[index] == usage)
        {
            return;
        }
    }
    if (scan->consumerCount < HID_HOST_CONSUMER_KEYS)
    {
        scan->consumer[scan->consumerCount++] = usage;
    }
}

/**
 * scan_covered() - Note a key or button the report can speak of.
 * @scan: what the report says
 * @usage: the usage
 */
static void scan_covered(struct InputScan *scan, ULONG usage)
{
    if (input_is_key(usage))
    {
        bitmap_set(scan->keysCovered, HID_USAGE_ID(usage), TRUE);
    }
    scan->buttonsCovered |= input_button(usage);
}

/**
 * scan_down() - Note a key, consumer key or button that is down.
 * @scan: what the report says
 * @usage: the usage
 */
static void scan_down(struct InputScan *scan, ULONG usage)
{
    if (input_is_key(usage))
    {
        bitmap_set(scan->keysDown, HID_USAGE_ID(usage), TRUE);
    }
    else if (HID_USAGE_PAGE(usage) == HID_PAGE_CONSUMER)
    {
        scan_consumer(scan, HID_USAGE_ID(usage));
    }
    scan->buttonsDown |= input_button(usage);
}

/**
 * scan_relative() - Note a movement.
 * @scan: what the report says
 * @usage: what moved
 * @value: how far
 */
static void scan_relative(struct InputScan *scan, ULONG usage, LONG value)
{
    switch (usage)
    {
    case HID_USAGE(HID_PAGE_GENERIC_DESKTOP, HID_DESKTOP_X):
        motion_add(&scan->dx, value);
        break;
    case HID_USAGE(HID_PAGE_GENERIC_DESKTOP, HID_DESKTOP_Y):
        motion_add(&scan->dy, value);
        break;
    case HID_USAGE(HID_PAGE_GENERIC_DESKTOP, HID_DESKTOP_WHEEL):
        motion_add(&scan->wheel, value);
        break;
    case HID_USAGE(HID_PAGE_CONSUMER, HID_CONSUMER_AC_PAN):
        motion_add(&scan->pan, value);
        break;
    case HID_USAGE(HID_PAGE_CONSUMER, INPUT_CONSUMER_VOLUME):
        motion_add(&scan->volume, value);
        break;
    default:
        break;
    }
}

/**
 * input_elements() - How many elements of a field are looked at.
 * @field: the field
 *
 * Return: its count, at most INPUT_ELEMENTS_MAX.
 */
static ULONG input_elements(const struct HidField *field)
{
    return field->count < INPUT_ELEMENTS_MAX ? field->count : INPUT_ELEMENTS_MAX;
}

/**
 * scan_variable() - Gather what a variable field says: one control an element.
 * @parsed: the descriptor
 * @field: the field
 * @mouse: it belongs to a mouse
 * @data: the report's data
 * @length: its length in octets
 * @scan: what the report says
 */
static void scan_variable(const struct HidDescriptor *parsed, const struct HidField *field, BOOL mouse,
                          const UBYTE *data, ULONG length, struct InputScan *scan)
{
    for (ULONG element = 0; element < input_elements(field); element++)
    {
        ULONG usage = hid_element_usage(parsed, field, element);

        if (!input_wanted(usage, mouse))
        {
            continue;
        }

        LONG value = input_value(field, element, data, length);

        if ((field->flags & HID_FIELD_RELATIVE) != 0)
        {
            scan_relative(scan, usage, value);
            continue;
        }
        scan_covered(scan, usage);
        if (value != 0)
        {
            scan_down(scan, usage);
        }
    }
}

/**
 * scan_range_covered() - Note the keys or buttons of one run of an array field's usages.
 * @scan: what the report says
 * @range: the run
 * @mouse: the field belongs to a mouse
 */
static void scan_range_covered(struct InputScan *scan, const struct HidUsageRange *range, BOOL mouse)
{
    ULONG limit = range->page == HID_PAGE_KEYBOARD ? HID_KEY_COUNT - 1 : HID_HOST_BUTTONS;
    ULONG last = range->last < limit ? range->last : limit;

    if (range->page != HID_PAGE_KEYBOARD && (range->page != HID_PAGE_BUTTON || !mouse))
    {
        return;
    }
    for (ULONG id = range->first; id <= last; id++)
    {
        scan_covered(scan, HID_USAGE(range->page, id));
    }
}

/**
 * scan_array_rolled_over() - Whether an array field reports that too many keys are down.
 * @parsed: the descriptor
 * @field: the field
 * @data: the report's data
 * @length: its length in octets
 *
 * Return: TRUE when one of its elements is the rollover error.
 */
static BOOL scan_array_rolled_over(const struct HidDescriptor *parsed, const struct HidField *field,
                                   const UBYTE *data, ULONG length)
{
    for (ULONG element = 0; element < input_elements(field); element++)
    {
        if (hid_get_array_usage(parsed, field, element, data, length) ==
            HID_USAGE(HID_PAGE_KEYBOARD, HID_KEY_ERROR_ROLLOVER))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * scan_array() - Gather what an array field says: each element names a usage that is on.
 * @parsed: the descriptor
 * @field: the field
 * @mouse: it belongs to a mouse
 * @data: the report's data
 * @length: its length in octets
 * @scan: what the report says
 */
static void scan_array(const struct HidDescriptor *parsed, const struct HidField *field, BOOL mouse,
                       const UBYTE *data, ULONG length, struct InputScan *scan)
{
    if (scan_array_rolled_over(parsed, field, data, length))
    {
        return;
    }
    for (ULONG index = 0; index < field->usageRanges; index++)
    {
        scan_range_covered(scan, &parsed->usages[field->usageFirst + index], mouse);
    }
    for (ULONG element = 0; element < input_elements(field); element++)
    {
        ULONG usage = hid_get_array_usage(parsed, field, element, data, length);

        if (usage != HID_USAGE_NONE && input_wanted(usage, mouse))
        {
            scan_down(scan, usage);
        }
    }
}

/**
 * input_field_of() - Whether a field carries data of an input report.
 * @field: the field
 * @id: the report's ID
 *
 * Return: TRUE for a data field of that input report.
 */
static BOOL input_field_of(const struct HidField *field, UBYTE id)
{
    return (BOOL)(field->kind == HID_REPORT_INPUT && field->reportId == id &&
                  (field->flags & HID_FIELD_CONSTANT) == 0);
}

/**
 * input_scan() - Gather what a report says.
 * @parsed: the descriptor
 * @id: the report's ID
 * @data: the report's data
 * @length: its length in octets
 * @scan: where it goes; cleared by the caller
 */
static void input_scan(const struct HidDescriptor *parsed, UBYTE id, const UBYTE *data, ULONG length,
                       struct InputScan *scan)
{
    for (ULONG number = 0; number < parsed->count.fields; number++)
    {
        const struct HidField *field = &parsed->fields[number];

        if (!input_field_of(field, id))
        {
            continue;
        }
        if ((field->flags & HID_FIELD_VARIABLE) != 0)
        {
            scan_variable(parsed, field, input_is_mouse(parsed, field), data, length, scan);
        }
        else
        {
            scan_array(parsed, field, input_is_mouse(parsed, field), data, length, scan);
        }
    }
}

/**
 * input_field_lists() - Whether a field lists a usage.
 * @parsed: the descriptor
 * @field: the field
 * @usage: the usage
 *
 * Return: TRUE when one of the field's runs of usages holds it.
 */
static BOOL input_field_lists(const struct HidDescriptor *parsed, const struct HidField *field, ULONG usage)
{
    for (ULONG index = 0; index < field->usageRanges; index++)
    {
        const struct HidUsageRange *range = &parsed->usages[field->usageFirst + index];

        if (range->page == HID_USAGE_PAGE(usage) && range->first <= HID_USAGE_ID(usage) &&
            HID_USAGE_ID(usage) <= range->last)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * input_report_lists() - Whether an input report can speak of a usage.
 * @parsed: the descriptor
 * @id: the report's ID
 * @usage: the usage
 *
 * Return: TRUE when one of the report's data fields lists it.
 */
static BOOL input_report_lists(const struct HidDescriptor *parsed, UBYTE id, ULONG usage)
{
    for (ULONG number = 0; number < parsed->count.fields; number++)
    {
        const struct HidField *field = &parsed->fields[number];

        if (input_field_of(field, id) && input_field_lists(parsed, field, usage))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * emit_key_ups() - Tell of the keys of a run that a report released.
 * @host: the host
 * @device: the device
 * @scan: what the report says
 * @first: the run's first usage ID
 * @last: its last
 */
static void emit_key_ups(const struct HidHost *host, struct HidDevice *device, const struct InputScan *scan,
                         ULONG first, ULONG last)
{
    for (ULONG usage = first; usage <= last; usage++)
    {
        if (bitmap_test(device->input.keys, usage) && bitmap_test(scan->keysCovered, usage) &&
            !bitmap_test(scan->keysDown, usage))
        {
            bitmap_set(device->input.keys, usage, FALSE);
            host->ops->key(host->context, device->id, (UWORD)usage, FALSE);
        }
    }
}

/**
 * emit_key_downs() - Tell of the keys of a run that a report pressed.
 * @host: the host
 * @device: the device
 * @scan: what the report says
 * @first: the run's first usage ID
 * @last: its last
 */
static void emit_key_downs(const struct HidHost *host, struct HidDevice *device, const struct InputScan *scan,
                           ULONG first, ULONG last)
{
    for (ULONG usage = first; usage <= last; usage++)
    {
        if (bitmap_test(scan->keysDown, usage) && !bitmap_test(device->input.keys, usage))
        {
            bitmap_set(device->input.keys, usage, TRUE);
            host->ops->key(host->context, device->id, (UWORD)usage, TRUE);
        }
    }
}

/**
 * consumer_listed() - Whether a list of consumer keys holds one.
 * @keys: the list
 * @count: its length
 * @usage: the key
 *
 * Return: TRUE when it does.
 */
static BOOL consumer_listed(const UWORD *keys, ULONG count, UWORD usage)
{
    for (ULONG index = 0; index < count; index++)
    {
        if (keys[index] == usage)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * emit_consumer_ups() - Tell of the consumer keys a report released.
 * @host: the host
 * @device: the device
 * @id: the report's ID
 * @scan: what the report says
 */
static void emit_consumer_ups(const struct HidHost *host, struct HidDevice *device, UBYTE id,
                              const struct InputScan *scan)
{
    struct HidInputState *input = &device->input;
    ULONG kept = 0;

    for (ULONG index = 0; index < input->consumerCount; index++)
    {
        UWORD usage = input->consumer[index];

        if (!consumer_listed(scan->consumer, scan->consumerCount, usage) &&
            input_report_lists(&device->parsed, id, HID_USAGE(HID_PAGE_CONSUMER, usage)))
        {
            host->ops->consumer(host->context, device->id, usage, FALSE);
        }
        else
        {
            input->consumer[kept++] = usage;
        }
    }
    input->consumerCount = kept;
}

/**
 * emit_consumer_downs() - Tell of the consumer keys a report pressed.
 * @host: the host
 * @device: the device
 * @scan: what the report says
 */
static void emit_consumer_downs(const struct HidHost *host, struct HidDevice *device, const struct InputScan *scan)
{
    struct HidInputState *input = &device->input;

    for (ULONG index = 0; index < scan->consumerCount; index++)
    {
        UWORD usage = scan->consumer[index];

        if (!consumer_listed(input->consumer, input->consumerCount, usage) &&
            input->consumerCount < HID_HOST_CONSUMER_KEYS)
        {
            input->consumer[input->consumerCount++] = usage;
            host->ops->consumer(host->context, device->id, usage, TRUE);
        }
    }
}

/**
 * emit_volume() - Turn a relative volume into key taps.
 * @host: the host
 * @device: the device
 * @steps: the volume's change, up when positive
 */
static void emit_volume(const struct HidHost *host, const struct HidDevice *device, LONG steps)
{
    UWORD usage = steps > 0 ? HID_CONSUMER_VOLUME_INCREMENT : HID_CONSUMER_VOLUME_DECREMENT;
    ULONG taps = (ULONG)(steps > 0 ? steps : -steps);

    if (taps > VOLUME_TAPS_MAX)
    {
        taps = VOLUME_TAPS_MAX;
    }
    for (ULONG tap = 0; tap < taps; tap++)
    {
        host->ops->consumer(host->context, device->id, usage, TRUE);
        host->ops->consumer(host->context, device->id, usage, FALSE);
    }
}

/**
 * emit_mouse() - Tell of the buttons a report changed, and of what it moved.
 * @host: the host
 * @device: the device
 * @scan: what the report says
 */
static void emit_mouse(const struct HidHost *host, struct HidDevice *device, const struct InputScan *scan)
{
    ULONG buttons = (device->input.buttons & ~scan->buttonsCovered) | scan->buttonsDown;

    if (buttons != device->input.buttons)
    {
        device->input.buttons = buttons;
        host->ops->buttons(host->context, device->id, buttons);
    }
    if (scan->dx != 0 || scan->dy != 0 || scan->wheel != 0 || scan->pan != 0)
    {
        host->ops->motion(host->context, device->id, scan->dx, scan->dy, scan->wheel, scan->pan);
    }
}

/**
 * hid_input_report() - Turn one input report into events.
 * @host: the host
 * @device: the device, its descriptor parsed
 * @id: the report's ID, 0 when the descriptor uses none
 * @data: the report's data, without its ID
 * @length: its length in octets
 *
 * A report with an ID the descriptor does not have, and an empty one, say nothing.
 */
void hid_input_report(const struct HidHost *host, struct HidDevice *device, UBYTE id, const UBYTE *data, ULONG length)
{
    struct InputScan scan;

    if (length == 0 || hid_find_report(&device->parsed, HID_REPORT_INPUT, id) == NULL)
    {
        return;
    }
    hid_clear(&scan, sizeof(scan));
    input_scan(&device->parsed, id, data, length, &scan);
    emit_key_ups(host, device, &scan, HID_KEY_A, HID_KEY_LEFT_CONTROL - 1);
    emit_key_ups(host, device, &scan, HID_KEY_LEFT_CONTROL, HID_KEY_COUNT - 1);
    emit_consumer_ups(host, device, id, &scan);
    emit_key_downs(host, device, &scan, HID_KEY_LEFT_CONTROL, HID_KEY_COUNT - 1);
    emit_key_downs(host, device, &scan, HID_KEY_A, HID_KEY_LEFT_CONTROL - 1);
    emit_consumer_downs(host, device, &scan);
    emit_volume(host, device, scan.volume);
    emit_mouse(host, device, &scan);
}

/**
 * hid_input_release() - Release everything a device holds down.
 * @host: the host
 * @device: the device
 *
 * The keys go up (the modifiers among them), then the consumer keys, then the buttons.
 */
void hid_input_release(const struct HidHost *host, struct HidDevice *device)
{
    struct HidInputState *input = &device->input;

    for (ULONG usage = HID_KEY_A; usage < HID_KEY_COUNT; usage++)
    {
        if (bitmap_test(input->keys, usage))
        {
            host->ops->key(host->context, device->id, (UWORD)usage, FALSE);
        }
    }
    for (ULONG index = 0; index < input->consumerCount; index++)
    {
        host->ops->consumer(host->context, device->id, input->consumer[index], FALSE);
    }
    if (input->buttons != 0)
    {
        host->ops->buttons(host->context, device->id, 0);
    }
    hid_clear(input, sizeof(*input));
}

/**
 * output_led() - Put one light into an output report, if the report has it.
 * @parsed: the descriptor
 * @id: the report's ID
 * @light: which light, counting from 0 in the order of enum HidHostLed
 * @on: whether it is lit
 * @data: the report's data
 * @length: its length in octets
 *
 * Return: TRUE when the report has the light.
 */
static BOOL output_led(const struct HidDescriptor *parsed, UBYTE id, ULONG light, BOOL on, UBYTE *data, ULONG length)
{
    ULONG usage = HID_USAGE(HID_PAGE_LED, HID_LED_NUM_LOCK + light);
    const struct HidField *field = NULL;
    ULONG place;

    while ((field = hid_find_usage(parsed, HID_REPORT_OUTPUT, usage, field, &place)) != NULL)
    {
        if (field->reportId == id && (field->flags & HID_FIELD_VARIABLE) != 0)
        {
            return hid_set_value(field, place, on, data, length);
        }
    }

    return FALSE;
}

/**
 * hid_output_leds() - Build an output report that sets the lock-key lights.
 * @parsed: the descriptor
 * @report: one of its output reports
 * @leds: the lights that are lit: enum HidHostLed bits
 * @buffer: where the report goes, as it is transferred: its ID first when the descriptor uses IDs
 * @capacity: the buffer's size in octets
 *
 * The whole report is built from the lights wanted, so that a device
 * never sees half a change; what else the report holds is zero.
 *
 * Return: the report's length in octets; 0 when the report has none of the lights or does not fit.
 */
ULONG hid_output_leds(const struct HidDescriptor *parsed, const struct HidReport *report, UBYTE leds, UBYTE *buffer,
                      ULONG capacity)
{
    ULONG size = hid_report_start(parsed, HID_REPORT_OUTPUT, report->id, buffer, capacity);
    ULONG prefix = hid_report_prefix(parsed);
    BOOL any = FALSE;

    if (size == 0)
    {
        return 0;
    }
    for (ULONG light = 0; light < HID_LED_COUNT; light++)
    {
        if (output_led(parsed, report->id, light, (BOOL)(((ULONG)leds >> light) & 1u), buffer + prefix, size - prefix))
        {
            any = TRUE;
        }
    }

    return any ? size : 0;
}
