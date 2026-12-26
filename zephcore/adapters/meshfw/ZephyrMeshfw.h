/*
 * SPDX-License-Identifier: MIT
 * ZephyrMeshfw - connects the portable firmware-update core (lib/meshfw) to a
 * repeater: radio, storage, clock, worker thread and trial guards. ADR 0022.
 *
 * Main thread only. Without CONFIG_ZEPHCORE_MESHFW no caller exists.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <mesh/Identity.h>
#include <helpers/NodePrefs.h>
#include <meshfw.h>

namespace mesh {
class ZephyrRTCClock;
}

/* What the adapter needs from the mesh; RepeaterMesh implements it. */
class MeshfwHost {
public:
	virtual bool meshfwSend(const struct meshfw_path *path, const uint8_t *frame, uint32_t len) = 0;
	virtual uint32_t meshfwAirtime(uint32_t len) = 0;
	virtual bool meshfwIdle() = 0;	/* not sending, not receiving, nothing queued */
	virtual void meshfwProbe(uint32_t what) = 0;
	virtual const mesh::LocalIdentity &meshfwIdentity() = 0;
	virtual void meshfwWake() = 0;			/* from any thread */
};

/* First, before storage is touched: knows whether this boot is a trial. */
void meshfw_early_init();
bool meshfw_trial();

/* Before the first use of the clock: never moves it back. */
void meshfw_restore_clock(mesh::ZephyrRTCClock &clock);
/* After an install whose storage was lost: the copies made before it. */
bool meshfw_restore_identity(mesh::LocalIdentity &id);
bool meshfw_prefs_readable();
bool meshfw_restore_prefs(NodePrefs &prefs);
void meshfw_prefs_restored();
/* A trial without an identity cannot go on: puts the old image back; does not return. */
void meshfw_give_up_trial();
/* The owner erased the node: the copies go too. */
void meshfw_forget_copies();

void meshfw_start(MeshfwHost *host);
/* Every pass of the event loop; returns ms until the next one is needed. */
uint32_t meshfw_loop();

void meshfw_note_frame(const uint8_t *frame, uint32_t len);
void meshfw_note_evidence(uint32_t bits);

/* True when the line was ours (or refused because of a trial) and reply is set.
 * May cut a trailing " force" off cmd when it returns false. */
bool meshfw_command(char *cmd, bool usb, char *reply, size_t cap);
