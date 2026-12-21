/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ag_line.c - the text of the gateway's AT commands (HFP 5.1): matching a
 * command whatever its case, reading the decimal numbers of its arguments,
 * and building results framed by CR LF.
 */

#include "hfp/ag_private.h"

/**
 * upper() - A letter in upper case.
 * @character: the character
 *
 * Return: it in upper case, any other character as it is.
 */
static char upper(char character)
{
    return character >= 'a' && character <= 'z' ? (char)(character - 'a' + 'A') : character;
}

/**
 * ag_match() - Whether a command begins with a name, whatever the case of either.
 * @line: the command
 * @name: the name
 * @exact: the command must be the name and nothing more
 *
 * Return: where the command goes on after the name; NULL when it does not match.
 */
const char *ag_match(const char *line, const char *name, BOOL exact)
{
    while (*name != '\0')
    {
        if (upper(*line) != upper(*name))
        {
            return NULL;
        }
        line++;
        name++;
    }

    return exact && *line != '\0' ? NULL : line;
}

/**
 * ag_number() - Read a decimal number.
 * @text: where it starts; moved past it
 * @value: where it goes
 *
 * Return: FALSE when there is no digit, or more than AG_NUMBER_DIGITS.
 */
BOOL ag_number(const char **text, ULONG *value)
{
    ULONG digits = 0;
    ULONG number = 0;

    while (**text >= '0' && **text <= '9')
    {
        if (++digits > AG_NUMBER_DIGITS)
        {
            return FALSE;
        }
        number = number * AG_DECIMAL + (ULONG)(**text - '0');
        (*text)++;
    }
    *value = number;

    return (BOOL)(digits > 0);
}

/**
 * ag_reply_text() - Add text to an answer.
 * @reply: the answer
 * @text: the text
 */
void ag_reply_text(struct AgReply *reply, const char *text)
{
    for (; *text != '\0'; text++)
    {
        if (reply->length == AG_REPLY_MAX)
        {
            reply->failed = TRUE;
            return;
        }
        reply->text[reply->length++] = *text;
    }
}

/**
 * ag_reply_number() - Add a decimal number to an answer.
 * @reply: the answer
 * @value: the number
 */
void ag_reply_number(struct AgReply *reply, ULONG value)
{
    char digits[AG_NUMBER_DIGITS + 2];
    ULONG at = sizeof(digits) - 1u;

    digits[at] = '\0';
    do
    {
        digits[--at] = (char)('0' + value % AG_DECIMAL);
        value /= AG_DECIMAL;
    } while (value != 0 && at > 0);
    ag_reply_text(reply, &digits[at]);
}

/**
 * ag_reply_result() - Add a result framed by CR LF (HFP 5.1).
 * @reply: the answer
 * @text: the result
 */
void ag_reply_result(struct AgReply *reply, const char *text)
{
    ag_reply_text(reply, "\r\n");
    ag_reply_text(reply, text);
    ag_reply_text(reply, "\r\n");
}
