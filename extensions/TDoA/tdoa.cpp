// Copyright (c) 2017 John Seamons, ZL4VO/KF6VO

#include "ext.h"	// all calls to the extension interface begin with "ext_", e.g. ext_register()

#include "kiwi.h"
#include "net.h"
#include "gps_.h"

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <math.h>
#include <strings.h>

//#define DEBUG_MSG	true
#define DEBUG_MSG	false

// The browser does the measuring; this server only says where it is.
//
// What reaches a receiver from the TDoA panel is opened by the page itself: one
// sound stream per station, each carrying the GPS stamp this server puts in its
// IQ packets (rx/iq_stamp.h), cross-correlated in the browser by
// web/extensions/TDoA/tdoa_*.js. So the server side of this extension has one
// job left -- hand the panel this receiver's own position, the one station in a
// measurement whose coordinates nobody had to mistype -- and must not grow back
// into the TDoA service the upstream client used to phone home to.
//
// The upstream version of this file sent "gps.a", a position encoded for the old
// client's enc() to decode. This tree's gps_t has no such field (which is why the
// extension was dropped out of the build), and a position the client cannot read
// without a decoder is a position the operator cannot check. So it goes out as
// plain numbers, and only when this receiver has actually resolved one: saying
// nothing is what makes the panel report "a position is needed" instead of
// planting a station at (0, 0), which is a real place in the Gulf of Guinea and
// would pull every fix toward it.

bool tdoa_msgs(char *msg, int rx_chan)
{
	if (strcmp(msg, "SET ext_server_init") == 0) {
		// One message, in the order the client tolerates any: it collects the
		// parameters and only builds its controls at "ready".
		//
		// The fix is copied out under the lock and the send happens outside it:
		// gps_lock is held by the gpsd reader and by the admin GPS page, and a web
		// socket write has no business being inside either.
		double lat, lon;
		int sats;

		{
			lock_holder holder(gps_lock);
			lat = gps.sgnLat;
			lon = gps.sgnLon;
			sats = gps.sats_used;
		}

		// no fix, no coordinates: the reason is in the note above this function
		char pos[64];
		const char* pos_s = "";

		if (lat != 0.0 || lon != 0.0) {
			snprintf(pos, sizeof(pos), "lat=%.6f lon=%.6f ", lat, lon);
			pos_s = pos;
		}

		ext_send_msg(rx_chan, DEBUG_MSG, "EXT %sgps=%d ready", pos_s, sats);
		return true;
	}

	return false;
}

void TDoA_main();

// Not EXT_FLAGS_HEAVY: that flag marks the extensions that run a decoder on the
// receiver's CPU and are counted as heavy in the channel log and by DRM's conflict
// check (rx/rx_util.cpp RX_CHAN_FREE_COUNT()). This one sends a position string and
// the browser does the measuring, so claiming a heavy slot would misreport the load
// -- for the same reason DRM.cpp says not to set it for itself. What this extension
// does cost is the sound channels a collection holds, and that is the operator's
// tdoa_nchans, enforced with the sampler identity in rx/iq_stamp.h.
ext_t tdoa_ext = {
	"TDoA",
	TDoA_main,
	NULL,
	tdoa_msgs,
	EXT_NEW_VERSION,
	EXT_NO_FLAGS
};

void TDoA_main()
{
	ext_register(&tdoa_ext);
}
