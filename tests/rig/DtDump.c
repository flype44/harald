/* SPDX-License-Identifier: MPL-2.0 */
/*
 * DtDump - a rig that prints the device tree Emu68 was started with, as
 * devicetree.resource holds it, in the text form of a device tree source:
 *
 *     DtDump >RAM:tree.dts
 *
 * A property whose value is printable text is printed as strings, one
 * whose length is a multiple of four as cells, any other as octets.
 */

#include <exec/types.h>
#include <proto/devicetree.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>

#define CELL_SIZE 4u      /* octets in a cell */
#define DEPTH_MAX 32u     /* the deepest node that is still indented */
#define PRINTABLE_FIRST 32 /* the first printable character */
#define PRINTABLE_LAST 126 /* the last */

APTR DeviceTreeBase; /* devicetree.resource */

/**
 * indent() - Print a line's indentation.
 * @depth: how deep the node is
 */
static void indent(ULONG depth)
{
    for (ULONG level = 0; level < depth && level < DEPTH_MAX; level++)
    {
        putchar('\t');
    }
}

/**
 * is_text() - Say whether a value is one or more printable strings.
 * @value: the value
 * @length: its length
 *
 * Return: TRUE when it ends in a NUL and holds only printable characters and single NULs.
 */
static BOOL is_text(const UBYTE *value, ULONG length)
{
    if (length == 0 || value[length - 1] != '\0' || value[0] == '\0')
    {
        return FALSE;
    }
    for (ULONG index = 0; index < length; index++)
    {
        BOOL printable = (BOOL)(value[index] >= PRINTABLE_FIRST && value[index] <= PRINTABLE_LAST);
        BOOL separator = (BOOL)(value[index] == '\0' && index > 0 && value[index - 1] != '\0');

        if (!printable && !separator)
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * print_text() - Print a value as strings.
 * @value: the value
 * @length: its length
 */
static void print_text(const UBYTE *value, ULONG length)
{
    for (ULONG index = 0; index < length; index += 1)
    {
        const char *text = (const char *)&value[index];

        printf("%s\"%s\"", index > 0 ? ", " : "", text);
        while (value[index] != '\0')
        {
            index++;
        }
    }
}

/**
 * print_numbers() - Print a value as cells or as octets.
 * @value: the value
 * @length: its length
 */
static void print_numbers(const UBYTE *value, ULONG length)
{
    if (length % CELL_SIZE == 0)
    {
        printf("<");
        for (ULONG index = 0; index < length; index += CELL_SIZE)
        {
            ULONG cell = ((ULONG)value[index] << 24) | ((ULONG)value[index + 1] << 16) |
                         ((ULONG)value[index + 2] << 8) | value[index + 3];

            printf("%s0x%02lx", index > 0 ? " " : "", (unsigned long)cell);
        }
        printf(">");
        return;
    }
    printf("[");
    for (ULONG index = 0; index < length; index++)
    {
        printf("%s%02x", index > 0 ? " " : "", value[index]);
    }
    printf("]");
}

/**
 * print_node() - Print a node, its properties and the nodes below it.
 * @key: the node
 * @depth: how deep it is
 */
static void print_node(APTR key, ULONG depth)
{
    CONST_STRPTR name = DT_GetKeyName(key);

    indent(depth);
    printf("%s {\n", depth == 0 ? "/" : (const char *)name);
    for (APTR property = DT_GetProperty(key, NULL); property != NULL; property = DT_GetProperty(key, property))
    {
        const UBYTE *value = DT_GetPropValue(property);
        ULONG length = DT_GetPropLen(property);

        indent(depth + 1);
        printf("%s", (const char *)DT_GetPropName(property));
        if (length > 0 && value != NULL)
        {
            printf(" = ");
            if (is_text(value, length))
            {
                print_text(value, length);
            }
            else
            {
                print_numbers(value, length);
            }
        }
        printf(";\n");
    }
    for (APTR child = DT_GetChild(key, NULL); child != NULL; child = DT_GetChild(key, child))
    {
        printf("\n");
        print_node(child, depth + 1);
    }
    indent(depth);
    printf("};\n");
}

/**
 * main() - Print the whole tree.
 *
 * Return: RETURN_OK, or RETURN_FAIL when the machine has no device tree.
 */
int main(void)
{
    DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
    APTR root = DeviceTreeBase != NULL ? DT_OpenKey((CONST_STRPTR) "/") : NULL;

    if (root == NULL)
    {
        printf("no devicetree.resource\n");
        return RETURN_FAIL;
    }
    printf("/dts-v1/;\n\n");
    print_node(root, 0);
    DT_CloseKey(root);

    return RETURN_OK;
}
