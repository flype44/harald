/* SPDX-License-Identifier: MPL-2.0 */
/*
 * words.h - what Harald's programs say of a device: its address, name and
 * kind in words, a pairing's outcome as a sentence, and the reading of what
 * the user types during a pairing.
 *
 * Portable: no operating-system calls, so the host tests run it
 * (tests/logic/words.c).
 */

#ifndef HARALD_TOOLS_WORDS_H
#define HARALD_TOOLS_WORDS_H

#include <exec/types.h>

#define WORDS_ADDRESS_SIZE 6u    /* the octets of a device address */
#define WORDS_ADDRESS_TEXT 18u   /* an address as text, with its NUL */
#define WORDS_NUMBER_DIGITS 6u   /* the digits of a pairing's number */
#define WORDS_NUMBER_TEXT 7u     /* such a number as text, with its NUL */
#define WORDS_PIN_MAX 16u        /* the characters of the longest PIN code */
#define WORDS_NOT_HEARD 0xFFFFFFFFu /* words_heard(): the device was not heard */

/* What is under way with a device. */
enum WordsDoing : UBYTE
{
    WORDS_IDLE,       /* nothing */
    WORDS_PAIRING,    /* it is being paired with */
    WORDS_CONNECTING, /* a connection to it is being made */
};

/* What words_state() puts into words. */
struct WordsState
{
    BOOL  connected; /* a connection to it is up */
    BOOL  paired;    /* its key is stored */
    BOOL  refused;   /* it refused the stored key */
    BOOL  guest;     /* it is paired for this connection only */
    UBYTE doing;     /* enum WordsDoing */
};

void words_address(char *text, const UBYTE *address);
ULONG words_append(char *text, ULONG size, const char *more);
ULONG words_append_number(char *text, ULONG size, ULONG number);
ULONG words_latin1(char *text, ULONG size, const char *utf8);
void words_device(char *text, ULONG size, const char *name, const UBYTE *address);
const char *words_kind(const UBYTE *classOfDevice);
const char *words_appearance(ULONG appearance);
const char *words_signal(LONG rssi);
ULONG words_signal_level(LONG rssi);
const char *words_type(BOOL le);
const char *words_state(const struct WordsState *state);
const char *words_service(ULONG uuid);
void words_heard(char *text, ULONG size, ULONG seconds);
const char *words_status(ULONG status);
void words_not_paired(char *text, ULONG size, ULONG status);
void words_number(char *text, ULONG number);
BOOL words_passkey(const char *text, ULONG *number);
BOOL words_pin(const char *text);

#endif /* HARALD_TOOLS_WORDS_H */
