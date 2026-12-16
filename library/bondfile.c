/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bondfile.c - the bond file on disk.
 *
 * DEVS:Harald/bonds holds the bonded devices and their link keys
 * (library/bonds.h has the format). It is read once, when the stack
 * starts, and taken whole or not at all. It is written anew after every
 * change: to a file beside it first, which then takes its name, so that a
 * crash mid-write leaves one good file.
 */

#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include "library/harald_private.h"

#define BOND_DRAWER "DEVS:Harald"          /* where the stack keeps its files */
#define BOND_FILE "DEVS:Harald/bonds"      /* the bond file */
#define BOND_FILE_NEW "DEVS:Harald/bonds.new" /* the bond file while it is being written */

/**
 * bondfile_read() - Read one file as a bond file into the stack's table.
 * @stack: the stack
 * @name: the file
 *
 * Return: FALSE when the file is not there or is no good bond file; the table is then as it was.
 */
static BOOL bondfile_read(struct Stack *stack, CONST_STRPTR name)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    struct DosLibrary *DOSBase = stack->base->dosBase;
    BPTR file = Open(name, MODE_OLDFILE);
    UBYTE *image = NULL;
    BOOL good = FALSE;
    LONG size = 0;

    if (file == 0)
    {
        return FALSE;
    }
    (void)Seek(file, 0, OFFSET_END);
    size = Seek(file, 0, OFFSET_BEGINNING);
    if (size > 0)
    {
        image = AllocVec((ULONG)size, MEMF_ANY);
    }
    if (image != NULL && Read(file, image, size) == size)
    {
        good = bonds_decode(image, (ULONG)size, stack->bonds, CORE_BONDS_MAX);
    }
    FreeVec(image);
    Close(file);

    return good;
}

/**
 * bondfile_load() - Read the bond file when the stack starts.
 * @stack: the stack
 *
 * When the bond file is missing or bad, the file a write left unfinished
 * beside it is tried: it is whole if it reads as a bond file.
 */
void bondfile_load(struct Stack *stack)
{
    if (!bondfile_read(stack, (CONST_STRPTR)BOND_FILE))
    {
        (void)bondfile_read(stack, (CONST_STRPTR)BOND_FILE_NEW);
    }
}

/**
 * bondfile_write() - Write a file image to the new bond file and give it the bond file's name.
 * @stack: the stack
 * @image: the image
 * @length: its length in octets
 */
static void bondfile_write(struct Stack *stack, const UBYTE *image, ULONG length)
{
    struct DosLibrary *DOSBase = stack->base->dosBase;
    BPTR drawer = Lock((STRPTR)BOND_DRAWER, SHARED_LOCK);

    if (drawer == 0)
    {
        drawer = CreateDir((STRPTR)BOND_DRAWER);
    }
    UnLock(drawer);

    BPTR file = Open((STRPTR)BOND_FILE_NEW, MODE_NEWFILE);

    if (file == 0)
    {
        return;
    }

    BOOL written = (BOOL)(Write(file, (APTR)image, (LONG)length) == (LONG)length);

    Close(file);
    if (written)
    {
        (void)DeleteFile((STRPTR)BOND_FILE);
        (void)Rename((STRPTR)BOND_FILE_NEW, (STRPTR)BOND_FILE);
    }
    else
    {
        (void)DeleteFile((STRPTR)BOND_FILE_NEW);
    }
}

/**
 * bondfile_save() - Write the stack's bonds to the bond file.
 * @stack: the stack
 */
void bondfile_save(struct Stack *stack)
{
    struct ExecBase *SysBase = stack->base->sysBase;
    ULONG size = bonds_size(stack->bonds, CORE_BONDS_MAX);
    UBYTE *image = AllocVec(size, MEMF_ANY);

    if (image != NULL && bonds_encode(stack->bonds, CORE_BONDS_MAX, image, size) == size)
    {
        bondfile_write(stack, image, size);
    }
    FreeVec(image);
}
