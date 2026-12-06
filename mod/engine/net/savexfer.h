/*
 * Battle Lab: a save game travels between the PCs of a running match (board mp-zt-crash-rejoin, step 2; design in
 * docs/MULTIPLAYER-ONLINE.md "Leaving a game"). See savexfer.c. Used by our wsock32 (yrqolnet.c).
 */
#pragma once
#include <stdint.h>

/* Addresses are the peer's address as the game knows it, in network byte order (LAN: its IPv4 address; online: its
   virtual address). */
/* How one of our datagrams reached us: what an answer needs. s: the game's socket it came in on (LAN; 0 online),
   port: the sender's port / socket number (network byte order), srcSock: our own socket number (online only). */
typedef struct {
	uintptr_t s;
	uint16_t port, srcSock;
} sx_via;

typedef struct {
	int (*send)(uint32_t addr, const void* data, int len);   /* one datagram to a match peer; 0 = sent */
	int (*peers)(uint32_t* out, int max);                    /* the match peers heard from lately; returns how many */
	int (*is_peer)(uint32_t addr);                           /* 1 = a match peer heard from lately */
	void (*heard)(uint32_t addr);                            /* a match peer talks to us about a save: still there */
	void (*learn)(uint32_t addr, const sx_via* via);         /* the one PC a restarted game expects its save from: a match peer from now on */
	void (*log)(const char* fmt, ...);
	/* Step 3b-1, the request: the one answer given to an address that is not a match peer (back the way its datagram
	   came in), and a restarted game's ask, which goes out through the game's own socket to an address it has no
	   match with (LAN only; online returns -1). 0 = sent. */
	int (*reply)(uint32_t addr, const sx_via* via, const void* data, int len);
	int (*send_any)(uint32_t addr, const void* data, int len);
} sx_host;

void sx_init(const sx_host* host);
/* 1 = one of our datagrams (magic, version, length and checksum all fit): never a packet for the game. */
int sx_is_ours(const void* data, int len);
/* One of our datagrams arrived from this address. Any thread. */
void sx_packet(uint32_t from, const void* data, int len, const sx_via* via);
