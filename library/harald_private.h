/* SPDX-License-Identifier: MPL-2.0 */
/*
 * harald.library internals.
 *
 * The library adds tasks, handles and messages to the core, never protocol.
 * One process, the stack, runs every core: it owns the transports, the
 * sessions and every table. A client's call is a message to it, answered at
 * once (api.c); what happens later reaches the client as an event message.
 *
 *   library.c   the resident structure and the standard vectors
 *   api.c       the client calls: each a round trip to the stack
 *   stack.c     the stack process: its loop, start and stop
 *   adapter.c   one controller: its transport, its core, its files
 *   session.c   sessions, the calls' work, events, the device table
 *   pairing.c   pairing requests, the agent, bonds
 *   channels.c  channels and listeners
 *   services.c  service queries and watches, what services keep with a bond
 *   gatt.c      requests to LE devices' attribute servers, their notifications
 *   records.c   the service records sessions publish, on every adapter
 *   bonds.c     the bond file's format
 *   bondfile.c  the bond file on disk
 *   trace.c     the packet trace file
 *   handles.c   handles
 */

#ifndef HARALD_PRIVATE_H
#define HARALD_PRIVATE_H

#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/io.h>
#include <exec/libraries.h>
#include <exec/ports.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <drv_timer.h>

#include <devices/hcitransport.h>
#include <libraries/harald.h>

#include "core/core.h"
#include "library/bonds.h"
#include "library/handles.h"

#define HARALD_LIBRARY_PRIORITY 0  /* library priority in the resident list */

#define STACK_ADAPTERS_MAX 4u      /* controllers at a time */
#define STACK_SESSIONS_MAX 16u     /* sessions at a time */
#define STACK_DEVICES_MAX 64u      /* devices remembered */
#define STACK_READS 4u             /* reads kept queued on a transport */
#define STACK_WRITES 8u            /* write requests per transport: none free is the back-pressure */
#define STACK_FILES 2u             /* firmware files a controller's setup holds at a time */
#define STACK_PACKET_SIZE 1030u    /* a packet buffer when the transport names no size: type, ACL header, 1024, a margin */
#define STACK_TRACE_SIZE (24u + 2048u) /* the trace's scratch: a record header and the largest packet traced */
#define STACK_SIGNAL_INTERVAL 10000u /* how often the signal of the connected devices is read, in milliseconds */
#define STACK_SIGNAL_STRONG (-60)   /* dBm from which a signal is strong */
#define STACK_SIGNAL_GOOD (-75)     /* dBm from which it is good */
#define STACK_SIGNAL_NEAR (-10)     /* a BR/EDR link: dB below the controller's aimed range down to which it is good */
#define STACK_PRIORITY 8           /* the stack process's priority: above its clients, and above the band in
                                      which schedulers such as Executive move tasks about (up to 5) */
#define STACK_STACK_SIZE 16384u    /* its stack in octets */
#define STACK_NO_SESSION (-1)      /* an adapter's discovery belongs to no session */
#define STACK_NO_DEVICE (-1)       /* no device: a link's, a pairing's */
#define STACK_NO_LINK (-1)         /* a device is not connected */
#define STACK_NO_CHANNEL (-1)      /* a channel waits for its connection: the core has none yet */
#define STACK_CHANNELS_MAX 16u     /* channels at a time */
#define STACK_LISTENERS_MAX 8u     /* PSMs listened on */
#define STACK_WATCHES_MAX 16u      /* services watched, over all sessions */
#define STACK_SEARCHES_MAX 8u      /* service queries waiting or under way */
#define STACK_CHANNEL_EVENTS 8u    /* payloads of one channel a client may hold unreplied */
#define STACK_GATT_MAX 16u         /* attribute requests waiting or under way */
#define STACK_NOTIFIES_MAX 16u     /* devices whose notifications sessions take, over all sessions */
#define STACK_RECORDS_MAX CORE_SDP_RECORDS_MAX /* service records published, over all sessions: what a core holds */
#define STACK_NO_RECORD (-1)       /* a record is not published on an adapter */

/* Kinds of handle; never 0. */
enum HandleKind : UBYTE
{
    HANDLE_SESSION = 1, /* a session */
    HANDLE_ADAPTER = 2, /* an adapter */
    HANDLE_DEVICE = 3,  /* a device */
    HANDLE_CHANNEL = 4, /* a channel */
    HANDLE_LISTENER = 5, /* a listener */
    HANDLE_RECORD = 6,   /* a published service record */
};

/* What a call asks of the stack. */
enum StackFunction : UWORD
{
    STACK_OPEN_SESSION,    /* arguments: the event port */
    STACK_CLOSE_SESSION,   /* the session */
    STACK_GET_ADAPTERS,    /* the session, the array, how many fit */
    STACK_GET_ADAPTER_INFO, /* the adapter, the structure, its size */
    STACK_START_DISCOVERY, /* the session, the adapter, the kinds */
    STACK_STOP_DISCOVERY,  /* the session, the adapter */
    STACK_GET_DEVICE_INFO, /* the device, the structure, its size */
    STACK_SET_TRACE,       /* the file's name, or NULL */
    STACK_STOP,            /* the task to tell when the stack has ended, the signals to tell it with */
    STACK_GET_DEVICES,     /* the session, the array, how many fit */
    STACK_FIND_DEVICE,     /* the session, the adapter, the address */
    STACK_REGISTER_AGENT,  /* the session */
    STACK_PAIR,            /* the session, the device */
    STACK_ANSWER_PAIRING,  /* the session, the device, accept, the number, the PIN */
    STACK_FORGET,          /* the session, the device */
    STACK_OPEN_CHANNEL,    /* the session, the device, the spec */
    STACK_LISTEN,          /* the session, the spec */
    STACK_SEND,            /* the channel, the payload, its length */
    STACK_CLOSE_CHANNEL,   /* the channel or the listener */
    STACK_WATCH_SERVICE,   /* the session, the UUID */
    STACK_QUERY_SERVICES,  /* the session, the device, the UUID */
    STACK_GET_SERVICES,    /* the session, the request, where to, how much fits */
    STACK_SET_DEVICE_DATA, /* the session, the device, the tag, the data, its length */
    STACK_GET_DEVICE_DATA, /* the session, the device, the tag, where to, how much fits */
    STACK_GATT_REQUEST,    /* the session, the device, the request */
    STACK_GATT_NOTIFY,     /* the session, the device, the first handle, the last handle */
    STACK_CONNECT,         /* the session, the device */
    STACK_DISCONNECT,      /* the session, the device */
    STACK_PUBLISH_SERVICE, /* the session, the record, its length */
    STACK_WITHDRAW_SERVICE, /* the session, the record's handle */
};

#define STACK_ARGUMENTS 5u /* arguments a call carries */

/* A client's call: a message to the stack, replied when it is done. */
struct StackCall
{
    struct Message message;                    /* to the stack's call port */
    UWORD          function;                   /* enum StackFunction */
    LONG           result;                     /* what the call returns */
    ULONG          arguments[STACK_ARGUMENTS]; /* by function */
};

/* An event on its way to a session. */
struct StackEvent
{
    struct HaraldEvent event;   /* what the client sees */
    ULONG              size;    /* the allocation's size: this structure and a payload after it */
    UWORD              session; /* the session's slot, for the reply */
};

/* A session. */
struct StackSession
{
    struct MsgPort *port;        /* the client's port for events */
    ULONG           outstanding; /* events the client has not replied */
    UBYTE          *services;    /* the answer to its last service query, or NULL */
    ULONG           servicesLength; /* that answer's length in octets */
    LONG            servicesRequest; /* the request it answers */
    BOOL            closed;      /* closed, and kept only until its events are back */
};

struct Stack;

/* One controller. */
struct StackAdapter
{
    struct Stack             *stack;                 /* the stack it belongs to */
    struct Core              *core;                  /* its core */
    struct IOStdReq          *control;               /* the request the unit was opened with; control operations */
    struct IOStdReq          *reads[STACK_READS];    /* always queued on the transport */
    struct IOStdReq          *writes[STACK_WRITES];  /* each with a packet buffer */
    UBYTE                    *files[STACK_FILES];    /* firmware files the core holds */
    struct HciTransportName   name;                  /* the transport device and unit */
    struct HciTransportQuery  query;                 /* what the transport said */
    ULONG                     packetSize;            /* the size of every packet buffer */
    LONG                      discoverySession;      /* the session whose discovery runs, or STACK_NO_SESSION */
    LONG                      discoveryRequest;      /* its request number */
    LONG                      pairSession;           /* the session whose pairing runs, or STACK_NO_SESSION */
    LONG                      pairRequest;           /* its request number */
    LONG                      pairDevice;            /* the device being paired with, or STACK_NO_DEVICE */
    LONG                      linkDevices[CORE_LINKS_MAX]; /* the device of each link, or STACK_NO_DEVICE */
    BOOL                      readBusy[STACK_READS];   /* the request is with the transport */
    BOOL                      writeBusy[STACK_WRITES]; /* the request is with the transport */
    BOOL                      open;                  /* the slot is in use */
    BOOL                      gone;                  /* the transport reported the controller gone */
};

/* A device the stack remembers. */
struct StackDevice
{
    struct CoreDevice device;   /* what is known about it */
    ULONG             lastSeen; /* orders the devices by when they were last heard of */
    LONG              link;     /* its link's number on the adapter, or STACK_NO_LINK */
    UBYTE             adapter;  /* the adapter's slot */
    BOOL              bonded;   /* its key is stored */
    BOOL              sessionPaired; /* LE: paired for this connection only, it gave no key to store */
    BOOL              apart;    /* a client disconnected it: it is not connected to by itself until one connects it */
    BOOL              heard;    /* it was heard since the stack started: heardAt is valid */
    ULONG             heardAt;  /* when it was last heard, in stack_now()'s milliseconds */
    BOOL              measured; /* linkRssi is valid: the controller said how well its connection is received */
    BYTE              linkRssi; /* that, as the core gives it (struct CoreLink.rssi) */
    BOOL              connecting; /* the stack asked for a connection to it that is not up yet */
    BOOL              gattBusy;   /* an attribute request runs on its connection */
};

/* A channel a session opened, or took from a listener. */
struct StackChannel
{
    LONG  session;     /* its session's slot; STACK_NO_SESSION when that closed it */
    LONG  device;      /* the device's slot */
    LONG  number;      /* the core's channel number, STACK_NO_CHANNEL while the connection is not up */
    UWORD psm;         /* the PSM */
    UBYTE security;    /* enum CoreSecurity */
    UBYTE adapter;     /* the adapter's slot */
    UBYTE outstanding; /* data events the client has not replied */
    BOOL  closing;     /* closed by this side: kept until the core says it is gone */
};

/* A PSM a session takes channels on. */
struct StackListener
{
    LONG  session;  /* its session's slot */
    UWORD psm;      /* the PSM */
    UBYTE security; /* enum CoreSecurity */
};

/* A service a session watches. */
struct StackWatch
{
    LONG  session; /* its session's slot */
    UWORD uuid;    /* the service's 16-bit UUID */
    BOOL  used;    /* the slot is in use */
};

/* A service query, waiting for its turn or under way. */
struct StackSearch
{
    LONG  session; /* who asked; STACK_NO_SESSION when the stack itself wants to know, for the watches */
    LONG  device;  /* the device's slot */
    LONG  request; /* the request number, 0 for the stack's own */
    ULONG order;   /* orders the queries by when they were made */
    UWORD uuid;    /* the service's 16-bit UUID */
    BOOL  used;    /* the slot is in use */
    BOOL  running; /* the core runs it */
};

/* A request to an LE device's attribute server, waiting for its turn or under way. */
struct StackGatt
{
    struct CoreGattRequest what;    /* the request; its value is in value */
    UBYTE                 *value;   /* a write's value, what.length octets; NULL without one */
    LONG                   session; /* who asked; STACK_NO_SESSION for the stack itself, or when the session closed */
    LONG                   device;  /* the device's slot */
    LONG                   request; /* the request number, 0 for the stack's own */
    ULONG                  order;   /* orders the requests by when they were made */
    UWORD                  probe;   /* the stack's own: the watched service it asks for, else 0 */
    BOOL                   used;    /* the slot is in use */
    BOOL                   running; /* the core runs it */
};

/* A session's wish for the values a device sends on its own. */
struct StackNotify
{
    LONG  session; /* its session's slot */
    LONG  device;  /* the device's slot */
    UWORD first;   /* the first attribute handle wanted */
    UWORD last;    /* the last */
    BOOL  used;    /* the slot is in use */
};

/* A service record a session publishes, the client's copy: on every adapter that runs. */
struct StackRecord
{
    LONG  session;                          /* its session's slot */
    LONG  numbers[STACK_ADAPTERS_MAX];      /* its number in each adapter's core, STACK_NO_RECORD where it is not */
    ULONG length;                           /* its length in octets */
    UBYTE data[HARALD_SERVICE_RECORD_SIZE]; /* the record: its attribute list */
};

/* The stack: everything the process owns. */
struct Stack
{
    struct HaraldBase  *base;                              /* the library */
    struct Task        *task;                              /* the process */
    struct MsgPort     *callPort;                          /* clients' calls */
    struct MsgPort     *ioPort;                            /* the transports' replies */
    struct MsgPort     *eventPort;                         /* the clients' replies to events */
    struct drv_timer    timer;                             /* the cores' next timeout */
    BPTR                traceFile;                         /* the packet trace, or 0 */
    ULONG               clock;                             /* counts device sightings */
    ULONG               signalDue;                         /* when the connected devices' signal is read next, in stack_now()'s milliseconds */
    LONG                nextRequest;                       /* the next request number */
    LONG                agentSession;                      /* the session that answers pairing questions, or STACK_NO_SESSION */
    BYTE                registrySignal;                    /* a transport listed a controller */
    BOOL                timerArmed;                        /* the timer request is under way */
    BOOL                quit;                              /* the stack was told to end */
    struct Task        *stopper;                           /* who to tell when it has ended */
    ULONG               stopperSignals;                    /* and with what */
    struct HandleTable  sessionHandles;                    /* sessions' handles */
    struct HandleTable  adapterHandles;                    /* adapters' handles */
    struct HandleTable  deviceHandles;                     /* devices' handles */
    struct HandleTable  channelHandles;                    /* channels' handles */
    struct HandleTable  listenerHandles;                   /* listeners' handles */
    struct HandleTable  recordHandles;                     /* published records' handles */
    ULONG               searchOrder;                       /* counts service queries */
    struct HandleSlot   sessionSlots[STACK_SESSIONS_MAX];  /* their bookkeeping */
    struct HandleSlot   adapterSlots[STACK_ADAPTERS_MAX];
    struct HandleSlot   deviceSlots[STACK_DEVICES_MAX];
    struct HandleSlot   channelSlots[STACK_CHANNELS_MAX];
    struct HandleSlot   listenerSlots[STACK_LISTENERS_MAX];
    struct HandleSlot   recordSlots[STACK_RECORDS_MAX];
    struct StackChannel channels[STACK_CHANNELS_MAX];      /* the channels */
    struct StackListener listeners[STACK_LISTENERS_MAX];   /* the listeners */
    struct StackWatch   watches[STACK_WATCHES_MAX];        /* the watched services */
    struct StackSearch  searches[STACK_SEARCHES_MAX];      /* the service queries */
    struct StackGatt    gatt[STACK_GATT_MAX];              /* the attribute requests */
    struct StackNotify  notifies[STACK_NOTIFIES_MAX];      /* the notifications wanted */
    struct StackRecord  records[STACK_RECORDS_MAX];        /* the published records */
    struct StackSession sessions[STACK_SESSIONS_MAX];      /* the sessions */
    struct StackAdapter adapters[STACK_ADAPTERS_MAX];      /* the controllers */
    struct StackDevice  devices[STACK_DEVICES_MAX];        /* the devices */
    struct Bond         bonds[CORE_BONDS_MAX];             /* the bonded devices, as the bond file holds them */
    UBYTE               traceScratch[STACK_TRACE_SIZE];    /* one trace record being put together */
};

/* The library base. */
struct HaraldBase
{
    struct Library         library;  /* exec library node; first, the base address */
    struct ExecBase       *sysBase;  /* exec.library, cached at init */
    struct DosLibrary     *dosBase;  /* dos.library */
    BPTR                   segList;  /* our segment list, returned by the last expunge */
    struct SignalSemaphore lock;     /* shared by every call, exclusive to start and stop the stack */
    struct Stack          *stack;    /* the running stack, or NULL */
};

/* What the starter hands the stack process, and gets back. */
struct StackStartup
{
    struct HaraldBase *base;    /* the library */
    struct Task       *starter; /* who waits */
    ULONG              signal;  /* what to signal it with */
    struct Stack      *stack;   /* set by the process: the stack, NULL when it could not start */
};

/* api.c: the library's vectors after the standard four. */
LONG HaraldStartStack(struct HaraldBase *base asm("a6"));
LONG HaraldStopStack(struct HaraldBase *base asm("a6"));
HaraldHandle HaraldOpenSession(struct MsgPort *eventPort asm("a0"), struct HaraldBase *base asm("a6"));
VOID HaraldCloseSession(HaraldHandle session asm("d0"), struct HaraldBase *base asm("a6"));
LONG HaraldGetAdapters(HaraldHandle session asm("d0"), HaraldHandle *adapters asm("a0"), ULONG max asm("d1"),
                       struct HaraldBase *base asm("a6"));
LONG HaraldGetAdapterInfo(HaraldHandle adapter asm("d0"), struct HaraldAdapterInfo *info asm("a0"),
                          ULONG size asm("d1"), struct HaraldBase *base asm("a6"));
LONG HaraldStartDiscovery(HaraldHandle session asm("d0"), HaraldHandle adapter asm("d1"), ULONG kinds asm("d2"),
                          struct HaraldBase *base asm("a6"));
LONG HaraldStopDiscovery(HaraldHandle session asm("d0"), HaraldHandle adapter asm("d1"),
                         struct HaraldBase *base asm("a6"));
LONG HaraldGetDeviceInfo(HaraldHandle device asm("d0"), struct HaraldDeviceInfo *info asm("a0"),
                         ULONG size asm("d1"), struct HaraldBase *base asm("a6"));
LONG HaraldSetTrace(CONST_STRPTR file asm("a0"), struct HaraldBase *base asm("a6"));
LONG HaraldGetDevices(HaraldHandle session asm("d0"), HaraldHandle *devices asm("a0"), ULONG max asm("d1"),
                      struct HaraldBase *base asm("a6"));
HaraldHandle HaraldFindDevice(HaraldHandle session asm("d0"), HaraldHandle adapter asm("d1"),
                              const UBYTE *address asm("a0"), struct HaraldBase *base asm("a6"));
LONG HaraldRegisterAgent(HaraldHandle session asm("d0"), struct HaraldBase *base asm("a6"));
LONG HaraldPair(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"));
LONG HaraldAnswerPairing(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), LONG accept asm("d2"),
                         ULONG number asm("d3"), CONST_STRPTR pin asm("a0"), struct HaraldBase *base asm("a6"));
LONG HaraldForget(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"));
LONG HaraldWatchService(HaraldHandle session asm("d0"), const struct HaraldUUID *service asm("a0"),
                        struct HaraldBase *base asm("a6"));
LONG HaraldQueryServices(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"),
                         const struct HaraldUUID *service asm("a0"), struct HaraldBase *base asm("a6"));
LONG HaraldGetServices(HaraldHandle session asm("d0"), LONG request asm("d1"), UBYTE *data asm("a0"),
                       ULONG size asm("d2"), struct HaraldBase *base asm("a6"));
LONG HaraldOpenChannel(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"),
                       const struct HaraldChannelSpec *spec asm("a0"), struct HaraldBase *base asm("a6"));
LONG HaraldListen(HaraldHandle session asm("d0"), const struct HaraldChannelSpec *spec asm("a0"),
                  struct HaraldBase *base asm("a6"));
LONG HaraldSend(HaraldHandle channel asm("d0"), const UBYTE *data asm("a0"), ULONG length asm("d1"),
                struct HaraldBase *base asm("a6"));
LONG HaraldCloseChannel(HaraldHandle channel asm("d0"), struct HaraldBase *base asm("a6"));
LONG HaraldSetDeviceData(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), ULONG tag asm("d2"),
                         const UBYTE *data asm("a0"), ULONG length asm("d3"), struct HaraldBase *base asm("a6"));
LONG HaraldGetDeviceData(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), ULONG tag asm("d2"),
                         UBYTE *data asm("a0"), ULONG size asm("d3"), struct HaraldBase *base asm("a6"));
LONG HaraldGattRequest(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"),
                       const struct HaraldGattRequest *request asm("a0"), struct HaraldBase *base asm("a6"));
LONG HaraldGattNotify(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), ULONG first asm("d2"),
                      ULONG last asm("d3"), struct HaraldBase *base asm("a6"));
LONG HaraldConnect(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"));
LONG HaraldDisconnect(HaraldHandle session asm("d0"), HaraldHandle device asm("d1"), struct HaraldBase *base asm("a6"));
LONG HaraldPublishService(HaraldHandle session asm("d0"), const UBYTE *record asm("a0"), ULONG length asm("d1"),
                          struct HaraldBase *base asm("a6"));
LONG HaraldWithdrawService(HaraldHandle session asm("d0"), LONG service asm("d1"), struct HaraldBase *base asm("a6"));

/* stack.c */
LONG stack_start(struct HaraldBase *base);
LONG stack_stop(struct HaraldBase *base);
LONG stack_round_trip(struct HaraldBase *base, struct StackCall *call);
ULONG stack_now(struct Stack *stack);

/* adapter.c */
void adapter_scan(struct Stack *stack);
void adapter_close(struct StackAdapter *adapter);
void adapter_reply(struct Stack *stack, struct IOStdReq *request);
void adapter_run(struct StackAdapter *adapter);

/* session.c */
void session_call(struct Stack *stack, struct StackCall *call);
void session_event_replied(struct Stack *stack, struct StackEvent *event);
BOOL session_any(const struct Stack *stack);
void session_notify(struct Stack *stack, LONG session, ULONG kind, const struct StackAdapter *adapter,
                    HaraldHandle device, LONG request, LONG error, ULONG status);
void session_question(struct Stack *stack, const struct StackAdapter *adapter, HaraldHandle device, ULONG kind,
                      ULONG number);
struct StackEvent *session_event_new(struct Stack *stack, ULONG extra);
void session_event_free(struct Stack *stack, struct StackEvent *event);
void session_event_put(struct Stack *stack, ULONG slot, struct StackEvent *event);
void session_send(struct Stack *stack, ULONG slot, const struct HaraldEvent *template);
void session_core_event(struct StackAdapter *adapter, const struct CoreEvent *event);
void session_adapter_removed(struct StackAdapter *adapter);
LONG session_slot(const struct Stack *stack, ULONG handle);
struct StackAdapter *session_adapter(struct Stack *stack, ULONG handle);
LONG session_device(struct Stack *stack, ULONG adapter, const struct CoreAddress *address, UBYTE kind);
LONG session_device_known(const struct Stack *stack, ULONG adapter, const struct CoreAddress *address, UBYTE kind);
void session_device_changed(struct Stack *stack, ULONG slot);

/* pairing.c */
LONG pairing_call(struct Stack *stack, struct StackCall *call);
LONG pairing_core_result(LONG result);
LONG pairing_device(const struct Stack *stack, ULONG handle);
struct Bond *pairing_bond(struct StackAdapter *adapter, const struct CoreAddress *address, UBYTE kind);
struct Bond *pairing_device_bond(struct Stack *stack, LONG device);
void pairing_measure(struct Stack *stack);
BOOL pairing_connected(const struct Stack *stack);
LONG pairing_connect(struct Stack *stack, LONG device);
void pairing_core_event(struct StackAdapter *adapter, const struct CoreEvent *event);
void pairing_adapter_running(struct StackAdapter *adapter);
void pairing_adapter_open(struct StackAdapter *adapter);
void pairing_session_closed(struct Stack *stack, LONG session);

/* channels.c */
LONG channels_call(struct Stack *stack, struct StackCall *call);
void channels_core_event(struct StackAdapter *adapter, const struct CoreEvent *event);
void channels_link_up(struct StackAdapter *adapter, LONG device);
void channels_link_down(struct StackAdapter *adapter, LONG device);
void channels_adapter_running(struct StackAdapter *adapter);
void channels_adapter_removed(struct StackAdapter *adapter);
void channels_session_closed(struct Stack *stack, LONG session);
void channels_data_replied(struct Stack *stack, HaraldHandle channel);

/* services.c */
LONG services_call(struct Stack *stack, struct StackCall *call);
void services_done(struct StackAdapter *adapter, UBYTE status);
void services_device_ready(struct Stack *stack, LONG device);
void services_link_up(struct StackAdapter *adapter);
void services_link_down(struct StackAdapter *adapter, LONG device);
void services_adapter_removed(struct StackAdapter *adapter);
void services_session_closed(struct Stack *stack, LONG session);
void services_probed(struct Stack *stack, LONG device, UWORD uuid, BOOL present);
void services_reconnect(struct Stack *stack);

/* gatt.c */
LONG gatt_call(struct Stack *stack, struct StackCall *call);
void gatt_run(struct StackAdapter *adapter);
void gatt_probe(struct Stack *stack, LONG device, UWORD uuid);
void gatt_core_event(struct StackAdapter *adapter, const struct CoreEvent *event);
void gatt_link_up(struct StackAdapter *adapter, LONG device);
void gatt_link_down(struct StackAdapter *adapter, LONG device);
void gatt_adapter_removed(struct StackAdapter *adapter);
void gatt_session_closed(struct Stack *stack, LONG session);

/* records.c */
LONG records_call(struct Stack *stack, struct StackCall *call);
void records_adapter_state(struct StackAdapter *adapter, UBYTE state);
void records_adapter_removed(struct StackAdapter *adapter);
void records_session_closed(struct Stack *stack, LONG session);

/* bondfile.c */
void bondfile_load(struct Stack *stack);
void bondfile_save(struct Stack *stack);

/* trace.c */
LONG trace_open(struct Stack *stack, CONST_STRPTR name);
void trace_close(struct Stack *stack);
void trace_packet(struct Stack *stack, const UBYTE *packet, ULONG length, BOOL received);

#endif /* HARALD_PRIVATE_H */
