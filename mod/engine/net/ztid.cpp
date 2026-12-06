/*
 * Friend keys (board mp-zt-friend-keys): one key per friendship, made from both players' ZeroTier identities.
 *
 * Board mp-zt-spoof-test showed that a modified client can send a frame from a friend's IPv6 address (ZeroTier checks
 * the sending node and its MAC, never the IP inside), so the sender address alone can't prove who a friend is.
 * Every ZeroTier node has a Curve25519 key pair; its node ID is a memory-hard hash of the public key, so a public
 * identity string can be checked against the node ID it claims (Identity::locallyValidate). Two nodes that know each
 * other's public identity agree on a shared secret (Identity::agree, the same thing ZeroTier itself uses per peer),
 * which nobody else can compute. zt.c signs every status frame between two friends with a key from that secret.
 *
 * Nothing secret is stored by us: the private key is ZeroTier's own identity.secret in the identity folder.
 * Uses ZeroTierOne's own code (inside libzt.lib), so nothing new is downloaded.
 */
#define _CRT_SECURE_NO_WARNINGS
#include "Constants.hpp"
#include "Identity.hpp"
#include "SHA512.hpp"

#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace ZeroTier;

static Identity* g_me;   /* our identity with its private key; null until loaded */

static Identity* load_from(const char* storage, uint64_t self, int* err)
{
	char path[MAX_PATH], buf[ZT_IDENTITY_STRING_BUFFER_LENGTH + 16];
	snprintf(path, sizeof path, "%s\\identity.secret", storage);
	FILE* fp = fopen(path, "rb");
	if (!fp) { *err = -1; return 0; }
	size_t n = fread(buf, 1, sizeof buf - 1, fp);
	fclose(fp);
	buf[n] = 0;
	while (n && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = 0;
	Identity* id = new Identity();
	int ok = id->fromString(buf) && id->hasPrivate() && id->address().toInt() == self;
	SecureZeroMemory(buf, sizeof buf);
	if (!ok) { delete id; *err = -2; return 0; }
	*err = 0;
	return id;
}

extern "C" int ztid_load(const char* storage, uint64_t self)
{
	int err;
	Identity* id = load_from(storage, self, &err);
	if (id) g_me = id;
	return err;
}

/* Board mp-streamer-mode-throwaway-id part 5: the Open room's throwaway identity, next to the real one, so a joiner's
   friend request sent to the room node can be checked (its key is made with the room's identity). storage NULL =
   forget it (back on our own ID). */
static Identity* g_room;
extern "C" int ztid_load_room(const char* storage, uint64_t self)
{
	if (Identity* old = g_room) { g_room = 0; delete old; }   /* 0 first: ztid_scrub must not find a freed one */
	if (!storage) return 0;
	int err;
	g_room = load_from(storage, self, &err);
	return err;
}

static int public_of(Identity* me, char* out, int size)
{
	if (!me || size <= 0) return 0;
	char buf[ZT_IDENTITY_STRING_BUFFER_LENGTH];
	me->toString(false, buf);
	int n = (int)strlen(buf);
	if (n >= size) return 0;
	memcpy(out, buf, n + 1);
	return n;
}

/* Our public identity string ("address:0:publickey"); returns its length, 0 = not loaded. */
extern "C" int ztid_public(char* out, int size) { return public_of(g_me, out, size); }
/* The room identity's public string (0 = none loaded). */
extern "C" int ztid_room_public(char* out, int size) { return public_of(g_room, out, size); }

/* A public identity string that claims to be `node`: 0 and the friendship key in key[32] when it really is that
   node's (format, address and the memory-hard address check), else -1. The check costs a few milliseconds of CPU
   and 2 MB of memory: zt.c caches results and limits how many it runs. */
static int key_with(Identity* me, const char* pub, uint64_t node, uint8_t key[32])
{
	if (!me) return -1;
	Identity peer;
	if (!peer.fromString(pub) || peer.hasPrivate() || peer.address().toInt() != node) return -1;
	if (!peer.locallyValidate()) return -1;
	uint8_t secret[ZT_SYMMETRIC_KEY_SIZE];
	if (!me->agree(peer, secret)) return -1;
	/* Label the use, so this key is never the one ZeroTier itself derives from the same secret. */
	static const char label[] = "Battle Lab friend key v1";
	uint8_t in[sizeof label - 1 + ZT_SYMMETRIC_KEY_SIZE], h[64];
	memcpy(in, label, sizeof label - 1);
	memcpy(in + sizeof label - 1, secret, ZT_SYMMETRIC_KEY_SIZE);
	SHA512(h, in, sizeof in);
	memcpy(key, h, 32);
	SecureZeroMemory(secret, sizeof secret);
	SecureZeroMemory(in, sizeof in);
	SecureZeroMemory(h, sizeof h);
	return 0;
}

extern "C" int ztid_friend_key(const char* pub, uint64_t node, uint8_t key[32]) { return key_with(g_me, pub, node, key); }
/* The same key, made with the room identity instead (part 5). */
extern "C" int ztid_room_key(const char* pub, uint64_t node, uint8_t key[32]) { return key_with(g_room, pub, node, key); }

/* 1 = libzt holds no node: the last one was stopped and its thread has finished with it. Not the same as what the
   zts_ calls go by: they take a node for stopped as soon as zts_node_stop was called, while its thread can run on for
   seconds (board bug-open-room-sends-fail-110; zt.c node_swap). libzt has no call for this, so read its own pointer:
   Controls.cpp's service thread sets it to null after deleting the node. */
namespace ZeroTier { class NodeService; extern NodeService* zts_service; }
extern "C" int ztid_node_gone(void) { return *(ZeroTier::NodeService* volatile*)&ZeroTier::zts_service == 0; }

/* Identity's private key block. The member is private and has no getter that isn't a copy; an explicit template
   instantiation may name it. */
C25519::Private* key_block(const Identity& id);
template<C25519::Private* Identity::*Member> struct KeyBlock
{
	friend C25519::Private* key_block(const Identity& id) { return id.*Member; }
};
template struct KeyBlock<&Identity::_privateKey>;

/* What ztid_scrub_copies looks for: the start (8 of 32 bytes, mixed, so the search never finds this) of each half of the
   private keys that were wiped. Too little of a key to be of use to anyone. */
static uint32_t g_marks[4][2];
static int g_nmarks;
static uint32_t mix(uint32_t w) { return (w ^ 0x5BD1E995u) * 0x9E3779B1u; }

static void remember(const uint8_t* key)
{
	for (int half = 0; half < 2 && g_nmarks < 4; half++) {
		uint32_t w[2];
		memcpy(w, key + 32 * half, 8);
		g_marks[g_nmarks][0] = mix(w[0]);
		g_marks[g_nmarks++][1] = mix(w[1]);
		SecureZeroMemory(w, sizeof w);
	}
}

/* The pointer goes first: an overwritten Identity still says hasPrivate(), so nobody may start using it any more. */
static void wipe(Identity*& which)
{
	Identity* const id = which;
	which = 0;
	C25519::Private* const key = id ? key_block(*id) : 0;
	if (!key) return;
	remember((const uint8_t*)key);
	SecureZeroMemory(key, sizeof *key);
}

/* Crash scrub: forget our private keys. Overwritten in place, never freed (board bug-crash-scrub-may-hang): the other
   threads are suspended while the dump is written, and the one that crashed or any of them may hold the heap lock. */
extern "C" void ztid_scrub(void)
{
	wipe(g_me);
	wipe(g_room);
}

/* Eight hex digits as the four bytes they spell; 0 = not hex. */
static int hex_word(const uint8_t* p, uint32_t* out)
{
	uint8_t b[4];
	for (int i = 0; i < 8; i++) {
		int const c = p[i];
		int const v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (v < 0) return 0;
		b[i / 2] = (uint8_t)(i & 1 ? b[i / 2] | v : v << 4);
	}
	memcpy(out, b, 4);
	return 1;
}

/* Wipes every copy of a marked key half in one stretch of memory. Another thread may take the memory away meanwhile. */
static int scrub_region(uint8_t* p, size_t n)
{
	int hits = 0;
	__try {
		for (size_t i = 0; i + 32 <= n; i++) {
			uint32_t w;
			memcpy(&w, p + i, 4);
			uint32_t const m = mix(w);
			for (int k = 0; k < g_nmarks; k++) {
				if (m != g_marks[k][0]) continue;
				memcpy(&w, p + i + 4, 4);
				if (mix(w) != g_marks[k][1]) continue;
				SecureZeroMemory(p + i, 32);
				hits++;
			}
			if (i + 64 > n || !hex_word(p + i, &w)) continue;   /* the text of identity.secret */
			uint32_t const h = mix(w);
			for (int k = 0; k < g_nmarks; k++)
				if (h == g_marks[k][0] && hex_word(p + i + 8, &w) && mix(w) == g_marks[k][1]) {
					SecureZeroMemory(p + i, 64);
					hits++;
				}
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
	}
	return hits;
}

/* Board bug-fulldump-zt-identity: a full-memory dump also holds the heap, where ZeroTier keeps its own copies of the
   private key (its node, the text of identity.secret as it read it). Nothing hands those out, so look through all
   writable memory for them. Call after ztid_scrub. Takes a second or two, no locks, no heap. Returns the copies wiped. */
extern "C" int ztid_scrub_copies(void)
{
	int hits = 0;
	MEMORY_BASIC_INFORMATION mi;
	for (uint8_t* at = 0; g_nmarks && VirtualQuery(at, &mi, sizeof mi) == sizeof mi; ) {
		uint8_t* const next = (uint8_t*)mi.BaseAddress + mi.RegionSize;
		DWORD const writable = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		/* not mapped files: a write there would change the file */
		if (mi.State == MEM_COMMIT && mi.Type != MEM_MAPPED && (mi.Protect & writable) && !(mi.Protect & PAGE_GUARD))
			hits += scrub_region((uint8_t*)mi.BaseAddress, mi.RegionSize);
		if (next <= at) break;
		at = next;
	}
	return hits;
}
