/*
 * Battle Lab: a custom map or a custom game mode pack travels from a room's host to a joiner that lacks it
 * (docs/MULTIPLAYER-ONLINE.md "Custom map download in the room", "Custom game mode download in the room"). See
 * mapxfer.c. Used by our wsock32 (yrqolnet.c); our Phobos calls its YRQoL_Net_Map* / YRQoL_Net_Mode* exports.
 */
#pragma once
#include <stdint.h>

/* Addresses are as the game knows them, in network byte order (LAN: the IPv4 address; online: the virtual address);
   ports are the sender's socket number, network byte order. */
typedef struct {
	/* one datagram to a player of our room, through the room's own lobby socket (LAN or online); 0 = sent */
	int (*send)(uint32_t addr, uint16_t port, const void* data, int len);
	void (*log)(const char* fmt, ...);
} mx_host;

void mx_init(const mx_host* host);
/* 1 = one of our datagrams (magic, version, length and checksum all fit): never a packet for the game. */
int mx_is_ours(const void* data, int len);
/* One of our datagrams arrived from this address and port. Any thread. */
void mx_packet(uint32_t from, uint16_t port, const void* data, int len);
/* The game thread, on every network call: the room as the packets show it. host = the room we joined (0 = none),
   joiners = the players in the room we host (none when we don't host). */
void mx_room(uint32_t host, uint16_t hostPort, const uint32_t* joiners, const uint16_t* ports, int n);
/* Our game sent its room options (cmd 23 text at packet offset 67; a host's "<settings>,...,<file>,<digest>:...")
   while hosting: the map we may serve. */
void mx_options_sent(const char* text, int len);
/* The terrain pack transfer (packxfer.c) rides in the same datagrams, as kind 2 (type bytes 0x21-0x2F). It registers here,
   so mapxfer.c doesn't need it: packet = a datagram of that kind (type = the low half, body), room = what mx_room says. */
typedef struct {
	void (*packet)(uint32_t from, uint16_t port, int type, const uint8_t* body, int len);
	void (*room)(uint32_t host, uint16_t hostPort, const uint32_t* joiners, const uint16_t* ports, int n);
	int (*pause)(int begin);   /* host: send no chunk now? begin: a map or a mode starts to go to a player */
} mx_pack_hooks;
extern mx_pack_hooks mx_pack;
#define MX_PACK_KIND 2
/* Builds a datagram of ours into f (12 bytes longer than the body); its length. */
int mx_frame(uint8_t* f, int type, const void* body, int len);
