/* SPDX-License-Identifier: MPL-2.0 */
/*
 * LockWho - a rig for a frozen screen (tests/README.md): say which task
 * holds the layer locks of every screen, and which tasks wait for them.
 *
 * It reads Intuition's and the layers' lists under Forbid() without
 * taking any lock itself, since a lock that is stuck is why it is run.
 * A machine that works shows no owners, or ones that change from run to
 * run; a frozen one shows the task that holds a lock for good and the
 * tasks queued behind it.
 */

#include <dos/dos.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <graphics/clip.h>
#include <graphics/layers.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <proto/dos.h>
#include <proto/exec.h>

#define INTUITION_VERSION 37 /* the oldest Intuition the program reads */
#define LINES_MAX 200u       /* lines it collects before it prints */
#define LINE_TEXT 120u       /* a line, with its NUL */
#define NAME_TEXT 40u        /* a name copied into a line */

/* What is collected under Forbid() and printed after it. */
struct Report
{
    ULONG count;                       /* lines collected */
    char  lines[LINES_MAX][LINE_TEXT]; /* the lines */
};

/**
 * report_add() - Start a new line of the report.
 * @report: the report
 *
 * Return: the line, empty; the last one again when the report is full.
 */
static char *report_add(struct Report *report)
{
    if (report->count < LINES_MAX)
    {
        report->count++;
    }
    report->lines[report->count - 1][0] = '\0';

    return report->lines[report->count - 1];
}

/**
 * line_text() - Add a text to a line, as far as it fits.
 * @line: the line
 * @text: the text, or NULL
 */
static void line_text(char *line, const char *text)
{
    ULONG length = 0;

    while (line[length] != '\0')
    {
        length++;
    }
    for (ULONG index = 0; text != NULL && text[index] != '\0' && index < NAME_TEXT && length < LINE_TEXT - 1; index++)
    {
        line[length++] = text[index];
    }
    line[length] = '\0';
}

/**
 * line_task() - Add a task's name to a line.
 * @line: the line
 * @task: the task, or NULL for none
 */
static void line_task(char *line, const struct Task *task)
{
    line_text(line, task == NULL ? "nobody" : (task->tc_Node.ln_Name != NULL ? task->tc_Node.ln_Name : "(unnamed)"));
}

/**
 * report_lock() - Add what a semaphore says: its owner and the tasks that wait for it.
 * @report: the report
 * @what: what the semaphore guards
 * @name: its name, or NULL
 * @lock: the semaphore
 *
 * A semaphore nobody holds and nobody waits for adds nothing.
 */
static void report_lock(struct Report *report, const char *what, const char *name, const struct SignalSemaphore *lock)
{
    const struct SemaphoreRequest *waiter = (const struct SemaphoreRequest *)lock->ss_WaitQueue.mlh_Head;

    if (lock->ss_Owner == NULL && waiter->sr_Link.mln_Succ == NULL)
    {
        return;
    }

    char *line = report_add(report);

    line_text(line, what);
    line_text(line, " \"");
    line_text(line, name);
    line_text(line, "\": held by ");
    line_task(line, lock->ss_Owner);
    for (; waiter->sr_Link.mln_Succ != NULL; waiter = (const struct SemaphoreRequest *)waiter->sr_Link.mln_Succ)
    {
        line_text(line, "; waits: ");
        line_task(line, waiter->sr_Waiter);
    }
}

/**
 * report_screen() - Add the locks of a screen and of its layers.
 * @report: the report
 * @screen: the screen
 */
static void report_screen(struct Report *report, const struct Screen *screen)
{
    report_lock(report, "screen", (const char *)screen->Title, &screen->LayerInfo.Lock);
    for (const struct Layer *layer = screen->LayerInfo.top_layer; layer != NULL; layer = layer->back)
    {
        const struct Window *window = layer->Window;

        report_lock(report, "  layer of window", window != NULL ? (const char *)window->Title : "(no window)",
                    &layer->Lock);
    }
}

/**
 * main() - Print who holds and who waits for the layer locks of every screen.
 *
 * Return: RETURN_OK, RETURN_FAIL without Intuition.
 */
int main(void)
{
    static struct Report report;
    struct IntuitionBase *intuition = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", INTUITION_VERSION);

    if (intuition == NULL)
    {
        return RETURN_FAIL;
    }
    Forbid();
    for (const struct Screen *screen = intuition->FirstScreen; screen != NULL; screen = screen->NextScreen)
    {
        report_screen(&report, screen);
    }
    Permit();
    for (ULONG index = 0; index < report.count; index++)
    {
        Printf((STRPTR)"%s\n", (ULONG)report.lines[index]);
    }
    Printf((STRPTR)"%ld lock(s) held or waited for.\n", report.count);
    CloseLibrary(&intuition->LibNode);

    return RETURN_OK;
}
