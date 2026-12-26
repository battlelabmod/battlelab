/* Battle Lab: a terrain pack travels from a room's host to a joiner that lacks it (packxfer.c). */
#ifndef BATTLELAB_PACKXFER_H
#define BATTLELAB_PACKXFER_H
#include "mapxfer.h"
void px_init(const mx_host* host);
/* Is this type of datagram (its low half) one the joiner sends? On a LAN those leave from a socket of its own (yrqolnet.c). */
int px_from_joiner(int type);
#endif
