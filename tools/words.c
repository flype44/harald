/* SPDX-License-Identifier: MPL-2.0 */
/*
 * words.c - what Harald's programs say of a device (tools/words.h).
 *
 * The kinds of device are those of the class of device (Assigned Numbers,
 * section 2.8); the outcomes of a pairing are the controller's status codes
 * (Core specification, Volume 1, Part F) that a user can cause or mend.
 */

#include "tools/words.h"

#define APPEARANCE_CATEGORY_SHIFT 6u      /* an appearance's category is above its six bits of sub-category */
#define APPEARANCE_SUBCATEGORY_MASK 0x3Fu /* the sub-category */
#define APPEARANCE_INPUT 0x00Fu           /* the category Human Interface Device */
#define NIBBLE_BITS 4u               /* bits in a hexadecimal digit */
#define NIBBLE_MASK 0x0Fu            /* one hexadecimal digit */
#define DECIMAL_BASE 10u             /* a pairing's number is written in decimal */
#define DECIMAL_DIGITS_MAX 10u       /* the digits of the largest 32-bit number */
#define ADDRESS_STEP 3u              /* characters an octet of an address takes: two digits and a colon */

#define UTF8_BAD 4u                  /* utf8_following(): no first octet of a character */
#define UTF8_LEAD_ASCII 0x80u        /* first octets below this stand for themselves */
#define UTF8_LEAD_TWO 0xC0u          /* the first octet of a two-octet character, and above */
#define UTF8_LEAD_THREE 0xE0u        /* of a three-octet character */
#define UTF8_LEAD_FOUR 0xF0u         /* of a four-octet character */
#define UTF8_LEAD_END 0xF8u          /* no first octet from here on */
#define UTF8_ASCII_MASK 0x7Fu        /* the bits of a one-octet character */
#define UTF8_LEAD_MASK 0x3Fu         /* the bits of a first octet, shifted right by the octets that follow */
#define UTF8_NEXT_MASK 0xC0u         /* what marks a following octet */
#define UTF8_NEXT_MARK 0x80u         /* its mark */
#define UTF8_NEXT_BITS 6u            /* the bits a following octet carries */
#define UTF8_NEXT_VALUE 0x3Fu        /* their mask */
#define NO_CHARACTER 0xFFFFFFFFu     /* utf8_take(): octets that are no character */
#define LATIN1_SPACE 0x20u           /* the first printing character */
#define LATIN1_TILDE 0x7Eu           /* the last one of ASCII */
#define LATIN1_HIGH 0xA0u            /* the first printing character of the upper half */
#define LATIN1_LAST 0xFFu            /* the last character */
#define LATIN1_UNKNOWN '?'           /* stands for a character Latin-1 lacks */

#define CLASS_MAJOR_OCTET 1u         /* the octet of a class of device with the major class */
#define CLASS_MINOR_OCTET 2u         /* the octet with the minor class */
#define CLASS_MAJOR_MASK 0x1Fu       /* the major class in its octet */
#define CLASS_MINOR_SHIFT 2u         /* the minor class in its octet, above the format bits */
#define MAJOR_AUDIO 4u               /* major class: audio/video */
#define MAJOR_PERIPHERAL 5u          /* major class: peripheral */
#define MAJOR_IMAGING 6u             /* major class: imaging */
#define PERIPHERAL_KEYS_SHIFT 4u     /* peripheral minor class: keyboard and pointing device bits, above the rest */
#define PERIPHERAL_REST_MASK 0x0Fu   /* peripheral minor class: what else it is */

#define SIGNAL_STRONG (-60)          /* dBm from which a signal is strong */
#define SIGNAL_GOOD (-75)            /* dBm from which it is good */
#define HEARD_NOW 5u                 /* seconds below which a device was heard just now */
#define SECONDS_PER_MINUTE 60u       /* from here on a time is given in minutes */

/* A code and what it is called. */
struct Words
{
    UBYTE       code; /* the code */
    const char *text; /* its words */
};

#define COUNT_OF(table) (sizeof(table) / sizeof((table)[0]))

static const char hexDigits[] = "0123456789ABCDEF";

/**
 * find_words() - Look a code up in a table.
 * @table: the table
 * @count: its entries
 * @code: the code
 *
 * Return: the code's words, NULL for a code the table lacks.
 */
static const char *find_words(const struct Words *table, ULONG count, ULONG code)
{
    for (ULONG index = 0; index < count; index++)
    {
        if (table[index].code == code)
        {
            return table[index].text;
        }
    }

    return NULL;
}

/**
 * words_address() - Write a device address as people write it.
 * @text: room for WORDS_ADDRESS_TEXT characters
 * @address: the six octets, most significant first
 */
void words_address(char *text, const UBYTE *address)
{
    for (ULONG index = 0; index < WORDS_ADDRESS_SIZE; index++)
    {
        text[index * ADDRESS_STEP] = hexDigits[address[index] >> NIBBLE_BITS];
        text[index * ADDRESS_STEP + 1] = hexDigits[address[index] & NIBBLE_MASK];
        text[index * ADDRESS_STEP + 2] = ':';
    }
    text[WORDS_ADDRESS_TEXT - 1] = '\0';
}

/**
 * words_append() - Add to a text what fits.
 * @text: the text so far, NUL-terminated
 * @size: the room there, at least 1
 * @more: what to add
 *
 * Return: the text's length afterwards.
 */
ULONG words_append(char *text, ULONG size, const char *more)
{
    ULONG length = 0;

    while (length + 1 < size && text[length] != '\0')
    {
        length++;
    }
    while (length + 1 < size && *more != '\0')
    {
        text[length++] = *more++;
    }
    text[length] = '\0';

    return length;
}

/**
 * words_append_number() - Add a number in decimal to a text, as far as it fits.
 * @text: the text so far, NUL-terminated
 * @size: the room there, at least 1
 * @number: the number
 *
 * Return: the text's length afterwards.
 */
ULONG words_append_number(char *text, ULONG size, ULONG number)
{
    char digits[DECIMAL_DIGITS_MAX + 1];
    ULONG first = DECIMAL_DIGITS_MAX;

    digits[first] = '\0';
    do
    {
        digits[--first] = (char)('0' + number % DECIMAL_BASE);
        number /= DECIMAL_BASE;
    } while (number != 0);

    return words_append(text, size, digits + first);
}

/**
 * utf8_following() - How many octets follow the first octet of a UTF-8 character.
 * @lead: the first octet
 *
 * Return: 0 to 3, UTF8_BAD for an octet that starts no character.
 */
static ULONG utf8_following(ULONG lead)
{
    if (lead < UTF8_LEAD_ASCII)
    {
        return 0;
    }
    if (lead < UTF8_LEAD_TWO || lead >= UTF8_LEAD_END)
    {
        return UTF8_BAD;
    }
    if (lead < UTF8_LEAD_THREE)
    {
        return 1;
    }

    return lead < UTF8_LEAD_FOUR ? 2 : 3;
}

/**
 * utf8_take() - Take one character off a UTF-8 text.
 * @cursor: where the character starts, not at the text's end; moved behind what was taken
 *
 * Return: the character's code point, NO_CHARACTER for octets that are none.
 */
static ULONG utf8_take(const UBYTE **cursor)
{
    const UBYTE *text = *cursor;
    ULONG lead = *text++;
    ULONG following = utf8_following(lead);
    ULONG point = following == 0 ? lead & UTF8_ASCII_MASK : lead & (UTF8_LEAD_MASK >> following);

    if (following == UTF8_BAD)
    {
        point = NO_CHARACTER;
        following = 0;
    }
    for (ULONG index = 0; index < following; index++)
    {
        if ((*text & UTF8_NEXT_MASK) != UTF8_NEXT_MARK)
        {
            point = NO_CHARACTER;
            break;
        }
        point = (point << UTF8_NEXT_BITS) | (*text++ & UTF8_NEXT_VALUE);
    }
    *cursor = text;

    return point;
}

/**
 * words_latin1() - Turn a UTF-8 text into what an Amiga font shows.
 * @text: where the Latin-1 text goes
 * @size: the room there, at least 1; what does not fit is left out
 * @utf8: the text in UTF-8
 *
 * A character Latin-1 lacks, a control character and octets that are no
 * character each become a question mark.
 *
 * Return: the Latin-1 text's length.
 */
ULONG words_latin1(char *text, ULONG size, const char *utf8)
{
    const UBYTE *cursor = (const UBYTE *)utf8;
    ULONG length = 0;

    while (*cursor != '\0' && length + 1 < size)
    {
        ULONG point = utf8_take(&cursor);
        BOOL printing = (BOOL)((point >= LATIN1_SPACE && point <= LATIN1_TILDE) ||
                               (point >= LATIN1_HIGH && point <= LATIN1_LAST));

        text[length++] = printing ? (char)point : LATIN1_UNKNOWN;
    }
    text[length] = '\0';

    return length;
}

/**
 * words_device() - What to call a device: its name, or else its address.
 * @text: where the words go
 * @size: the room there, at least WORDS_ADDRESS_TEXT
 * @name: the device's name in UTF-8; NULL or "" when it is unknown
 * @address: its address, most significant octet first
 */
void words_device(char *text, ULONG size, const char *name, const UBYTE *address)
{
    if (name == NULL || words_latin1(text, size, name) == 0)
    {
        words_address(text, address);
    }
}

/**
 * peripheral_kind() - The kind of a device of the peripheral major class.
 * @minor: its minor class
 *
 * Return: the kind in words.
 */
static const char *peripheral_kind(ULONG minor)
{
    static const char *const keys[] = {NULL, "keyboard", "mouse", "keyboard and mouse"};
    static const struct Words rest[] = {
        {1, "joystick"},
        {2, "gamepad"},
        {3, "remote control"},
        {5, "drawing tablet"},
    };
    const char *kind = keys[(minor >> PERIPHERAL_KEYS_SHIFT) & (COUNT_OF(keys) - 1)];

    if (kind == NULL)
    {
        kind = find_words(rest, COUNT_OF(rest), minor & PERIPHERAL_REST_MASK);
    }

    return kind != NULL ? kind : "input device";
}

/**
 * imaging_kind() - The kind of a device of the imaging major class.
 * @minor: its minor class, a bit for each thing the device is
 *
 * Return: the kind in words: the first of printer, scanner, camera and display that the device is.
 */
static const char *imaging_kind(ULONG minor)
{
    static const struct Words kinds[] = {
        {0x20, "printer"},
        {0x10, "scanner"},
        {0x08, "camera"},
        {0x04, "display"},
    };

    for (ULONG index = 0; index < COUNT_OF(kinds); index++)
    {
        if (minor & kinds[index].code)
        {
            return kinds[index].text;
        }
    }

    return "imaging device";
}

/**
 * words_kind() - The kind of a device in words, from its class of device.
 * @classOfDevice: the three octets, most significant first
 *
 * Return: the kind, "" when the class does not say.
 */
const char *words_kind(const UBYTE *classOfDevice)
{
    static const char *const majors[] = {"", "computer", "phone", "network access point", "audio",
                                         "input device", "imaging device", "wearable", "toy", "health device"};
    static const struct Words audio[] = {
        {1, "headset"},
        {2, "hands-free set"},
        {4, "microphone"},
        {5, "speaker"},
        {6, "headphones"},
        {8, "car audio"},
        {10, "hi-fi"},
    };
    ULONG major = classOfDevice[CLASS_MAJOR_OCTET] & CLASS_MAJOR_MASK;
    ULONG minor = (ULONG)classOfDevice[CLASS_MINOR_OCTET] >> CLASS_MINOR_SHIFT;
    const char *kind = NULL;

    if (major == MAJOR_PERIPHERAL)
    {
        return peripheral_kind(minor);
    }
    if (major == MAJOR_IMAGING)
    {
        return imaging_kind(minor);
    }
    if (major == MAJOR_AUDIO)
    {
        kind = find_words(audio, COUNT_OF(audio), minor);
    }
    if (kind == NULL)
    {
        kind = major < COUNT_OF(majors) ? majors[major] : "";
    }

    return kind;
}

/**
 * words_appearance() - The kind of an LE device in words, from its appearance (Assigned Numbers, 2.6).
 * @appearance: the appearance: a category in the bits from APPEARANCE_CATEGORY_SHIFT up, a sub-category below
 *
 * Return: the kind, "" when the appearance does not say.
 */
const char *words_appearance(ULONG appearance)
{
    static const struct Words categories[] = {
        {0x001, "phone"},        {0x002, "computer"},       {0x003, "watch"},
        {0x004, "clock"},        {0x005, "display"},        {0x006, "remote control"},
        {0x007, "glasses"},      {0x008, "tag"},            {0x009, "keyring"},
        {0x00A, "media player"}, {0x00B, "barcode scanner"}, {0x00C, "thermometer"},
        {0x00D, "heart rate sensor"}, {0x00F, "input device"}, {0x021, "speaker"},
        {0x022, "audio source"}, {0x025, "headphones"},     {0x029, "hearing aid"},
        {0x02A, "game controller"},
    };
    static const struct Words inputs[] = {
        {1, "keyboard"}, {2, "mouse"},   {3, "joystick"},        {4, "gamepad"},  {5, "drawing tablet"},
        {6, "card reader"}, {7, "pen"}, {8, "barcode scanner"}, {9, "touchpad"}, {10, "presentation remote"},
    };
    ULONG category = appearance >> APPEARANCE_CATEGORY_SHIFT;
    const char *kind = NULL;

    if (category == APPEARANCE_INPUT)
    {
        kind = find_words(inputs, COUNT_OF(inputs), appearance & APPEARANCE_SUBCATEGORY_MASK);
    }
    if (kind == NULL)
    {
        kind = find_words(categories, COUNT_OF(categories), category);
    }

    return kind != NULL ? kind : "";
}

/**
 * words_signal() - A signal strength in words.
 * @rssi: the strength in dBm
 *
 * Return: "strong", "good" or "weak".
 */
const char *words_signal(LONG rssi)
{
    static const char *const levels[] = {"weak", "good", "strong"};

    return levels[words_signal_level(rssi)];
}

/**
 * words_signal_level() - A signal strength as one of three levels.
 * @rssi: the strength in dBm
 *
 * Return: 0 for weak, 1 for good, 2 for strong.
 */
ULONG words_signal_level(LONG rssi)
{
    return (ULONG)(rssi >= SIGNAL_GOOD) + (ULONG)(rssi >= SIGNAL_STRONG);
}

/**
 * words_type() - Which of the two radios a device uses.
 * @le: it is an LE device
 *
 * Return: "LE" or "Classic".
 */
const char *words_type(BOOL le)
{
    return le ? "LE" : "Classic";
}

/**
 * words_state() - How things stand with a device, for a list.
 * @state: what is known
 *
 * What the user has to act on comes first, then what is under way, then
 * what is.
 *
 * Return: the words, "" for a device that is neither paired nor connected.
 */
const char *words_state(const struct WordsState *state)
{
    static const char *const doing[] = {[WORDS_PAIRING] = "Pairing...", [WORDS_CONNECTING] = "Connecting..."};

    if (state->refused)
    {
        return "Key refused";
    }
    if (state->doing != WORDS_IDLE)
    {
        return doing[state->doing];
    }
    if (state->connected)
    {
        return state->guest ? "Paired until disconnect" : "Connected";
    }

    return state->paired ? "Paired" : "";
}

/**
 * words_service() - What a service is for, by its 16-bit UUID.
 * @uuid: the UUID
 *
 * Return: the words, NULL for a service without any.
 */
const char *words_service(ULONG uuid)
{
    static const struct WideWords
    {
        UWORD       code; /* the UUID */
        const char *text; /* its words */
    } services[] = {
        {0x110B, "sound (speaker or headphones)"},
        {0x1124, "keyboard and mouse input (HID)"},
        {0x1812, "keyboard and mouse input (HID over GATT)"},
    };

    for (ULONG index = 0; index < COUNT_OF(services); index++)
    {
        if (services[index].code == uuid)
        {
            return services[index].text;
        }
    }

    return NULL;
}

/**
 * words_heard() - Say how long ago a device was last heard.
 * @text: where the words go
 * @size: the room there, at least 1
 * @seconds: how long ago, WORDS_NOT_HEARD for a device that was not
 */
void words_heard(char *text, ULONG size, ULONG seconds)
{
    text[0] = '\0';
    if (seconds == WORDS_NOT_HEARD)
    {
        (void)words_append(text, size, "not since the stack was started");
    }
    else if (seconds < HEARD_NOW)
    {
        (void)words_append(text, size, "just now");
    }
    else
    {
        BOOL minutes = (BOOL)(seconds >= SECONDS_PER_MINUTE);

        (void)words_append_number(text, size, minutes ? seconds / SECONDS_PER_MINUTE : seconds);
        (void)words_append(text, size, minutes ? " min ago" : " s ago");
    }
}

/**
 * words_status() - Why a pairing failed, as a sentence.
 * @status: the controller's status code
 *
 * Return: the sentence, NULL for a status that has none.
 */
const char *words_status(ULONG status)
{
    static const struct Words sentences[] = {
        {0x04, "the device did not answer. Is it in pairing mode and near?"},
        {0x05, "the device or you refused, or the numbers did not match."},
        {0x06, "the device no longer knows this computer. Forget it here and pair again."},
        {0x08, "the connection to the device was lost. Is it near?"},
        {0x09, "the adapter has no room for another connection."},
        {0x0D, "the device refused the connection."},
        {0x0E, "the device refused the connection."},
        {0x0F, "the device refused the connection."},
        {0x10, "the device did not take the connection in time."},
        {0x13, "the device ended the connection."},
        {0x14, "the device ended the connection."},
        {0x15, "the device was switched off."},
        {0x16, "the connection was ended here."},
        {0x17, "too many attempts. Wait a while and try again."},
        {0x18, "the device or you refused."},
        {0x1F, "the connection ended before the devices were paired."},
        {0x22, "the device stopped answering."},
    };

    return find_words(sentences, COUNT_OF(sentences), status);
}

/**
 * words_not_paired() - Say that a pairing failed, and why.
 * @text: where the words go
 * @size: the room there, at least 1
 * @status: the controller's status code
 *
 * A status without a sentence of its own is given as its number.
 */
void words_not_paired(char *text, ULONG size, ULONG status)
{
    const char *sentence = words_status(status);
    char number[] = "status 00.";

    number[sizeof(number) - 4] = hexDigits[(status >> NIBBLE_BITS) & NIBBLE_MASK];
    number[sizeof(number) - 3] = hexDigits[status & NIBBLE_MASK];
    text[0] = '\0';
    (void)words_append(text, size, "Not paired: ");
    (void)words_append(text, size, sentence != NULL ? sentence : number);
}

/**
 * words_number() - Write a pairing's number as its six digits.
 * @text: room for WORDS_NUMBER_TEXT characters
 * @number: the number, 0 to 999999
 */
void words_number(char *text, ULONG number)
{
    for (ULONG index = WORDS_NUMBER_DIGITS; index > 0; index--)
    {
        text[index - 1] = (char)('0' + number % DECIMAL_BASE);
        number /= DECIMAL_BASE;
    }
    text[WORDS_NUMBER_DIGITS] = '\0';
}

/**
 * words_passkey() - Read the number a user typed during a pairing.
 * @text: what was typed
 * @number: where the number goes
 *
 * Return: FALSE for anything but one to six digits.
 */
BOOL words_passkey(const char *text, ULONG *number)
{
    ULONG value = 0;
    ULONG length = 0;

    while (text[length] >= '0' && text[length] <= '9' && length < WORDS_NUMBER_DIGITS)
    {
        value = value * DECIMAL_BASE + (ULONG)(text[length] - '0');
        length++;
    }
    *number = value;

    return (BOOL)(length > 0 && text[length] == '\0');
}

/**
 * words_pin() - Check the PIN code a user typed.
 * @text: what was typed
 *
 * Return: FALSE for anything but 1 to WORDS_PIN_MAX characters.
 */
BOOL words_pin(const char *text)
{
    ULONG length = 0;

    while (text[length] != '\0' && length <= WORDS_PIN_MAX)
    {
        length++;
    }

    return (BOOL)(length > 0 && length <= WORDS_PIN_MAX);
}
