/*
 * Battle Lab online transport: ZeroTier (libzt) with an invite code. Board ticket mp-zt-transport,
 * design in docs/MULTIPLAYER-ONLINE.md ("Architecture", "The invite code", "Transport frames").
 * Shared by our wsock32 (yrqolnet.c) and the test bridge (tools/netpeer/ztbridge.c).
 *
 * Never log the invite code, its secret or a full node ID (the host's node ID is most of the code):
 * logs name members by their virtual address, which is keyed on the code and says nothing without it.
 */
#pragma once
#include <stdint.h>

#define ZT_CODE_LEN 12           /* canonical code: 12 Crockford base32 characters (no dashes) */
#define ZT_BROADCAST 0xFFFFFFFFu /* zt_send destination: every member */

/* A verified packet for the program: src = the sender's virtual address (the 4 IPX node bytes, big-endian). */
typedef void (*zt_deliver_fn)(uint32_t srcVaddr, uint16_t srcSock, uint16_t dstSock, const char* data, int len);
typedef void (*zt_log_fn)(const char* fmt, ...);
/* Something the player must be told (board mp-zt-versiongate). kind ZT_NOTICE_REFUSED: the host turned us away
   (text = the pop-up's message); ZT_NOTICE_TURNED_AWAY: we (the host) turned a joiner away (text = a chat line). */
typedef void (*zt_notice_fn)(int kind, const char* text);
#define ZT_NOTICE_REFUSED 1
#define ZT_NOTICE_TURNED_AWAY 2
#define ZT_NOTICE_HOST_LEFT 3      /* yrqolnet.c: the host of the room we're in left (text = the message box) */
#define ZT_NOTICE_KICKED 4         /* yrqolnet.c: the host removed us from its room, LAN or online (board x7nplk) */
/* A member is gone (board mp-zt-hostleave): reason ZT_LEFT_BYE (said goodbye, or the host no longer lists it) or
   ZT_LEFT_SILENT (not heard from for 15 s: crash, Alt+F4, lost connection). */
typedef void (*zt_left_fn)(uint32_t vaddr, int reason);
#define ZT_LEFT_BYE 1
#define ZT_LEFT_SILENT 2
#define ZT_LEFT_NEWCODE 3          /* the host made a new room code (board bug-newcode-joiners-wrong-notice) */
#define ZT_IDENT_MAX 256
/* Player names in the member list (board mp-room-add-friend-joiners): a joiner only hears the host's game packets
   (star session), so the host sends each member's player name with T_MEMBERS. name_of: the host's lookup (1 = known,
   out = up to 15 characters); name_learn: a joiner is told a member's name. Both may be NULL; zt.c calls them
   without its member lock held. */
typedef int (*zt_name_of_fn)(uint32_t vaddr, char out[16]);
typedef void (*zt_name_learn_fn)(uint32_t vaddr, const char* name);

typedef struct {
	const char* storage;      /* identity folder (created if missing) */
	unsigned short port;      /* ZeroTier's own UDP port on this PC (0 = 9994) */
	int host;                 /* 1 = anchor: the code is our node ID + secret */
	char secret[8];           /* host: 4 base32 characters ("" = stored in <storage>\battlelab.secret, made once) */
	char code[ZT_CODE_LEN + 1]; /* joiner: the canonical code */
	zt_deliver_fn deliver;
	zt_log_fn log;            /* may be NULL */
	zt_notice_fn notice;      /* may be NULL */
	zt_left_fn left;          /* may be NULL; called with zt.c's member lock held: don't call back into zt.c */
	int pongDelayMs;          /* tests only (ztbridge): answer pings this much later, to fake a slow link */
	int approval;             /* host: strangers wait at the door until zt_door_decide (board mp-zt-host-approval) */
	int statusMs;             /* diagnostics (board bug-late-online-match-stall): > 0 = log a "zt: tick" line this often
	                             (members, last heard, data frames in / out, failed sends, node offline) */
	zt_name_of_fn name_of;    /* may be NULL (see above) */
	zt_name_learn_fn name_learn; /* may be NULL (see above) */
	int roomId;               /* 1 = an Open room's host runs under a throwaway identity in <storage>\room (board
	                             mp-streamer-mode-throwaway-id; zt.c node_swap) */
} zt_config;

/* Tidies a code the player typed (spaces, dashes, lower case, I/L -> 1, O -> 0) into out[ZT_CODE_LEN + 1].
   Returns 0 when it's a valid code, else -1 (too short / too long) or -2 (characters a code can't contain). */
int zt_parse_code(const char* in, char* out);

/* The code for a host node ID + 4-character secret (tests: tools/netpeer/ztbridge). 0 = ok. */
int zt_make_code(uint64_t node, const char* secret, char* out);

/* Starts ZeroTier in a thread of its own and returns at once. */
int zt_start(const zt_config* cfg);

/* 0 off, 1 starting, 2 on the network, 3 connected (joiner: the host answered; host: ready for joiners),
   4 refused (joiner: the host runs a different version or files; no more hellos until the session restarts). */
int zt_state(void);
/* 1 once the node failed to start (or to come back after a switch of identity): zt_state() is 0 and zt_start refuses
   until the game restarts (board bug-net-start-fail-stuck-starting). */
int zt_failed(void);

/* Sessions (board mp-zt-codebox): switch at runtime between hosting (host = 1; newSecret = 1 replaces the code's
   secret, so the old code stops working; 2 = the same unless the config pins the secret: board mp-zt-code-rotate,
   every Host Game), joining `code` (host = 0) and idle (host = 0, code NULL or ""). Says goodbye
   to the old session's members first. Returns 0, -1 for a bad code, -2 when ZeroTier isn't started. A config with
   host = 0 and no code starts idle. */
int zt_session(int host, const char* code, int newSecret);
/* 0 idle, 1 host, 2 joiner. */
int zt_session_kind(void);
/* Board mp-zt-rejoin-online: the session's code (canonical, ZT_CODE_LEN + 1 chars: the host's own, or the one joined)
   and the kind (1 host, 2 joiner); -1 idle or not known. Never log it. */
int zt_session_code(char* out);
/* Board mp-zt-rejoin-online: hosting again after a restart, the players of the match (virtual addresses, host order)
   come back in past friends only and the door. Call after zt_session; the next zt_session clears it. */
void zt_rejoin_allow(const uint32_t* vaddrs, int n);
/* Friends-only room (board 7oa10x7ua7y2vc83a6le): while hosting, a newcomer not on our friends list (zt_presence_set,
   not a request we sent) is turned away at once with T_DENIED flag D_FRIENDS, even with the right code and with the
   door question off. Players already in the room stay. */
void zt_set_friends_only(int on);
int zt_friends_only(void);
/* A new host secret while idle (no session): 0, or -1 while hosting / joining (use zt_session(1, NULL, 1) to re-key
   a hosted room). */
int zt_new_secret(void);
/* This install's host code (canonical, ZT_CODE_LEN + 1 chars); -1 until the node is up, and while it switches
   identity. While an Open room runs, the code of the room's throwaway identity. Never log it. */
int zt_my_code(char* out);
/* The same code made from our real identity (whose node part is the Friend Code), whatever identity runs now. */
int zt_real_code(char* out);
/* Sends one frame to a member (by virtual address) or to all (ZT_BROADCAST). Returns 0 when sent to at least
   one member, -1 when not connected or nobody has that address. */
int zt_send(uint32_t dstVaddr, uint16_t srcSock, uint16_t dstSock, const char* data, int len);
#ifdef ZT_BRIDGE
/* Test bridge only (build-net.ps1 defines ZT_BRIDGE for ztbridge.exe, never for the game): one data frame straight to
   NODE, member or not, signed with the session's key, as a modified client could send it (board
   bug-net-joiner-takes-data-from-anyone). 0 = sent, -1 = no session key or no socket. */
int zt_test_send_node(uint64_t node, uint16_t srcSock, uint16_t dstSock, const char* data, int len);
/* Test bridge only: can the node send at all? One empty datagram to our real ID. 1 = sent, 0 = refused (no route)
   or no socket (board bug-open-room-sends-fail-110). */
int zt_test_can_send(void);
/* Test bridge only: the pause between the old node and the new one in node_swap (1000 ms in the game). A short one makes
   a restart that does not wait for the old node to end fail nearly every time instead of one time in twenty. */
void zt_test_swap_pause(int ms);
#endif

/* active = the program wants the session (an IPX socket is open). Going inactive says goodbye to every member
   and stops hellos; going active again starts over (joiner: hello to the host). */
void zt_set_active(int active);

int zt_member_count(void);

/* Reconnect (board z3tfuhu9z4m38c9282la): the game sent a match packet (silent members are kept while matches
   run); zt_offline = ZeroTier reports our own node offline. */
void zt_match_activity(void);
/* Board 1154gsqb3y2em1kv4hl5: the game sent a lobby packet (it is out of the match); a joiner whose host left calls
   that host again only after this. */
void zt_lobby_activity(void);
/* Board mp-zt-crashscrub: wipe codes, secrets and keys from memory before a crash dump (online is dead after). */
void zt_scrub(void);
int zt_scrub_copies(void);
/* The same for a folder or file path in global memory (see zt.c: never empty one instead). */
void zt_scrub_path(char* path, int size);
int zt_offline(void);
/* the game is closing: tell friends we went offline (an empty status) */
void zt_presence_bye(void);
/* Milliseconds since any member was last heard from (0x7FFFFFFF with none). */
unsigned long zt_heard_ms(void);

/* Ping (board mp-zt-ping): every member pings every other member every 2 s (frames 6 ping / 7 pong). For a member's
   virtual address: its smoothed round trip in ms (0 = not measured yet) and path (0 unknown, 1 relayed, 2 direct).
   Returns 0 when it is a member, -1 otherwise. */
int zt_member_ping(uint32_t vaddr, int* rttMs, int* path);
/* Milliseconds since that member's last frame of any kind; -1 = not a member. */
long zt_member_heard_ms(uint32_t vaddr);
/* The node ID of the session member at this virtual address (0 = not a member we know). */
uint64_t zt_member_node(uint32_t vaddr);
uint64_t zt_real_node(uint64_t node);   /* the friend behind an Open room's node, or node itself */

/* ---- version gate (board mp-zt-versiongate) ----
   Every hello carries this install's identity: "v=<Battle Lab version>
rules=<hash>
art=..
ai=..
engine=..

   name=<player name>
" (hashes: FNV-1a 64 folded to 8 hex digits over each group's files, see zt.c). The host
   compares it with its own and answers a mismatch with a refusal carrying its identity, so both sides can say exactly
   what differs. Neither side lets the other into the session. */

/* Builds the identity text from the game folder ("" = current folder). tamper = a group name whose hash is
   altered (tests only; NULL normally). Returns the length. */
int zt_ident_build(const char* gameDir, const char* version, const char* name, const char* tamper, char* out, int size);

/* Our identity; a joiner sends no hello and a host answers none until it is set. */
void zt_set_ident(const char* ident);

/* Compares two identities. 0 = they match. Otherwise writes the joiner's pop-up text (mine = the joiner's) and the
   host's chat line into the buffers (either may be NULL). */
int zt_ident_compare(const char* joiner, const char* host, char* joinerText, int jsize, char* hostText, int hsize);

/* Friends' presence (board mp-zt-codebox step 2): every 4 s our blob ("name\tstatus\tcode") goes to each friend's
   node, whatever the session does; frames from any node are kept for 15 s (a non-friend's = a friend request). */
/* The last nreq of the n nodes are friend requests: they get "name	Friend request	" instead of the blob. */
/* tokens (board mp-friendcode-token): nreq strings of ZT_FTOK_LEN + 1 chars, the request rows' friend tokens in the
   same order (a malformed one, or tokens NULL = none: a player on the new build drops that request). */
void zt_presence_set(const uint64_t* friends, int n, int nreq, const char* blob, const char* tokens);
/* Our friend token (the Friend Code's private 5 characters, friend.token): 0 with out filled (size >= 6), -1 not
   loaded yet. A stranger's key frame and friend request are kept only when they carry it. */
#define ZT_FTOK_LEN 5
int zt_friend_token(char* out, int size);
/* The i-th node heard from in the last 15 s: 0 with its node, blob, age, smoothed round trip (0 = not yet) and
   path (0 unknown, 1 relayed, 2 direct); -1 past the end. */
int zt_presence_get(int i, uint64_t* node, char* blob, int size, int* ageMs, int* rttMs, int* path);
/* Board mp-streamer-mode-throwaway-id part 5: an Open room's host accepted the friend request we sent to its room
   node; 1 = asked (the room node, our request row) is really real (its Friend Code), once per Accept; 0 = none. */
int zt_accepted(uint64_t* asked, uint64_t* real);
/* The node ID inside an invite code (0 = not a code), and ours (0 until the node is up). */
uint64_t zt_code_node(const char* code);
uint64_t zt_self_node(void);
/* The other side's Battle Lab version from the last version check that failed (refused us / we refused them);
   "" when none (board mp-zt-errors: Copy details). */
void zt_remote_version(char* out, int size);

/* Host approval (board mp-zt-host-approval). Host: the next stranger waiting at the door who wasn't asked about
   yet (1 = got one: node + name from its identity), whether it still calls, and the answer. Joiner: 1 while the
   host has us waiting at the door. */
int zt_door_pending(uint64_t* node, char* name, int size);
int zt_door_still_there(uint64_t node);
int zt_door_denies(uint64_t node);   /* host: times this player was turned away in this room (board z0re5wa9feepncgaayqn) */
void zt_door_decide(uint64_t node, int allow);
/* Host: the game removed the player at this virtual address from the room; a door Allow for them is forgotten, so
   they ask again (board kick-forgets-door). A Deny stays. */
void zt_door_forget(uint32_t vaddr);
/* Host: the game got a join request (cmd 6) from this member. 0 = a player removed from the room who wasn't let in
   again yet: the request is not handed to the game and the host is asked (zt_door_pending) or it is turned away;
   1 = hand it on (board bug-kick-rejoin-skips-door). */
int zt_door_join(uint32_t vaddr);
int zt_door_waiting(void);
