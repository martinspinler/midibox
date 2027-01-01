#include <stddef.h>
#include "midi.h"

#define MIDI_TC_INTERNAL

/* MIDI from host is ignored when no midibox SysEx came within this time */
#define KEEP_ALIVE_TIMEOUT_US 2000000

using namespace midi;

static uint32_t next_tick = 0;
static uint32_t last_keep_alive = 0;
static bool keep_alive_valid = false;

struct global_state gs;
struct layer_state ls[LAYERS];

struct midi_changes {
	uint8_t gs_enabled : 1;
	uint8_t gs_tempo : 1;
	uint8_t program : 1;
	uint8_t volume: 1;
	uint8_t harmonic_bar_set : 1;
	uint8_t all : 1;
	uint8_t pedal_cc : 8;
	uint8_t pedal_mode : 8;
	uint8_t active : 1;
	uint8_t transposition_extra_active : 1;
#if 0
	uint8_t part: 1;
#endif
};

static uint8_t pedal_value[PEDALS] = {0};

static unsigned long last_s2_note_on_time[25];
static unsigned long last_s2_note_off_time[25];

/* Timing state for the TOGGLE_PUSH hybrid pedal modes.
 * press_time - timestamp per pedal, shared between layers
 * press_orig - per-layer: bit 7 = tracking flag, other bits: *_status value at press time.
 *            - On release, bit 7 cleared. */
static unsigned long pedal_press_time[PEDALS];
static uint8_t pedal_press_orig[LAYERS][PEDALS];

void midi_handle_tc();

static void keep_alive_received()
{
	last_keep_alive = micros();
	keep_alive_valid = true;
}

/* Must be called periodically: the expiration is latched, otherwise
 * the host would look alive again after the 32b micros() overflow (71 min) */
static void keep_alive_check()
{
	if (keep_alive_valid && (uint32_t) (micros() - last_keep_alive) >= KEEP_ALIVE_TIMEOUT_US)
		keep_alive_valid = false;
}

static bool host_midi_allowed()
{
	keep_alive_check();
	return gs.r.check_keep_alive == 0 || keep_alive_valid;
}

void midi_loop()
{
	keep_alive_check();

	MS1.read();
#ifdef MIDIBOX_HAVE_PORT1
	MS2.read();
#endif
	MU.read();

#ifdef MIDI_TC_INTERNAL
	uint32_t us, period;

	/* Compare only the difference: the 32b micros() overflows every 71 min */
	us = micros();
	if ((int32_t) (us - next_tick) >= 0) {
		period = 60000000 / (gs.tempo * 24);
		next_tick += period;
		/* Too late for the next tick too: don't try to catch up */
		if ((int32_t) (us - next_tick) >= 0)
			next_tick = us + period;
		midi_handle_tc();
	}
#endif
}

void midi_change_tempo(unsigned long t)
{
	gs.tempo = t % 1000;
	if (gs.tempo == 0)
		gs.tempo = 120;
	next_tick = micros();
}

void sendMidiLocalCTL(char state)
{
	for (char i = 0; i < LAYERS; i++) {
		MS1.sendControlChange(LocalControl, state ? 127 : 0, i+1);
	}
}

void sendMidiAllOff()
{
	for (char i = 0; i < 16; i++) {
		MS1.sendControlChange(AllSoundOff, 0, i+1);
		MS1.sendControlChange(ResetAllControllers, 0, i+1);
		MS1.sendControlChange(AllNotesOff, 0, i+1);
	}
}

static const char roland_sysex_header[4] = {0x41, 0x10, 0x42, 0x12};

/* data is without 0xF0 / 0xF7 */
int8_t roland_sysex_begin(unsigned char * data)
{
	uint8_t i = sizeof(roland_sysex_header);
	memcpy(data, roland_sysex_header, i);
	return i;
}

/* length is only for the user part */
int8_t roland_sysex_finish(unsigned char * data, uint8_t length)
{
	const uint8_t o = sizeof(roland_sysex_header);
	uint8_t i;

	unsigned char crc = 0;

	for (i = 0; i < length; i++) {
		crc += data[o + i];
	}

	data[o + i] = 128 - (crc & 0x7F);
	return o + i + 1;
}

void layer2reg(struct layer_state &lr)
{
	lr.r.transposition = lr.transposition + 0x40;
	lr.r.transposition_extra = lr.transposition_extra + 0x40;
#if 0
	lr.r.release = lr.release + 0x40;
	lr.r.attack = lr.attack + 0x40;
	lr.r.cutoff = lr.cutoff + 0x40;
	lr.r.decay = lr.decay + 0x40;
#endif
}

void reg2layer(struct layer_state &lr)
{
	lr.transposition = lr.r.transposition - 0x40;
	lr.transposition_extra = lr.r.transposition_extra - 0x40;
#if 0
	lr.release = lr.r.release - 0x40;
	lr.attack = lr.r.attack - 0x40;
	lr.cutoff = lr.r.cutoff - 0x40;
	lr.decay = lr.r.decay - 0x40;
#endif
}

void gs2reg(struct global_state &gs)
{
	gs.r.tempo_lsb = (gs.tempo >> 0) & 0x7F;
	gs.r.tempo_msb = (gs.tempo >> 7) & 0x7F;
}

void reg2gs(struct global_state &gs)
{
	gs.tempo  = gs.r.tempo_lsb << 0;
	gs.tempo |= gs.r.tempo_msb << 7;
}

void midi_inform_lr_change(uint8_t l, uint8_t reg, uint8_t len)
{
	uint8_t m[4];

	m[0] = MIDIBOX_SYSEX_ID1;
	m[1] = (MIDIBOX_CMD_READ_REQ << 4) | (l);
	m[2] = reg;
	m[3] = len;
	midi_handle_controller_cmd(1, m, 4);
}

/* TODO */

void _layer_handle_pedal_input(struct layer_state & lr, struct layer_state_reg & lr_from_r, int pedal, uint8_t val)
{
	uint8_t i = lr.index;
	uint8_t cc, pm;
	unsigned long now, elapsed;
	uint8_t orig;

	cc = lr_from_r.pedals[pedal].cc;
	pm = lr_from_r.pedals[pedal].mode;

	if (pm == PEDAL_MODE_NORMAL) {
		MS1.sendControlChange(cc, val, i + 1);
		if (cc == PortamentoTime) {
			lr.r.portamento_time = val;
			midi_inform_lr_change(i, offsetof(struct layer_state_reg, portamento_time), 1);
		}
	} else if (pm == PEDAL_MODE_TOGGLE_ACT) {
		if (val != 0) {
			lr.r.active_status = lr.r.active_status ? 0 : 1;
		}
	} else if (pm == PEDAL_MODE_PUSH_ACT) {
		if (lr.r.active)
			lr.r.active_status = val ? 0 : 1;
		else
			lr.r.active_status = val ? 1 : 0;
	} else if (pm == PEDAL_MODE_TOGGLE_PUSH_ACT) {
		/* Hybrid mode: short press = TOGGLE; long press = PUSH. */
		if (val != 0 && !(pedal_press_orig[i][pedal] & 0x80)) {
			pedal_press_time[pedal] = micros();
			pedal_press_orig[i][pedal] = 0x80 | lr.r.active_status;
			lr.r.active_status = lr.r.active ? 0 : 1;
		} else if (val == 0 && (pedal_press_orig[i][pedal] & 0x80)) {
			now = micros();
			elapsed = now - pedal_press_time[pedal];
			orig = pedal_press_orig[i][pedal] & 0x01;
			pedal_press_orig[i][pedal] = 0;

			if (elapsed < 800000UL) {
				/* Short press: TOGGLE (flip from original). */
				lr.r.active_status = orig ? 0 : 1;
			} else {
				/* Long press: PUSH (restore to configured active state). */
				lr.r.active_status = lr.r.active;
			}
		}
	} else if (pm == PEDAL_MODE_TOGGLE_TRANS_EXTRA) {
		if (val != 0) {
			lr.r.transposition_extra_status = lr.r.transposition_extra_status ? 0 : 1;
		}
	} else if (pm == PEDAL_MODE_PUSH_TRANS_EXTRA) {
		if (lr.r.transposition_extra_active)
			lr.r.transposition_extra_status = val ? 0 : 1;
		else
			lr.r.transposition_extra_status = val ? 1 : 0;
	} else if (pm == PEDAL_MODE_TOGGLE_PUSH_TRANS) {
		/* Hybrid mode: short press = TOGGLE; long press = PUSH. */
		if (val != 0 && !(pedal_press_orig[i][pedal] & 0x80)) {
			pedal_press_time[pedal] = micros();
			pedal_press_orig[i][pedal] = 0x80 | lr.r.transposition_extra_status;
			lr.r.transposition_extra_status = lr.r.transposition_extra_active ? 0 : 1;
		} else if (val == 0 && (pedal_press_orig[i][pedal] & 0x80)) {
			now = micros();
			elapsed = now - pedal_press_time[pedal];
			orig = pedal_press_orig[i][pedal] & 0x01;
			pedal_press_orig[i][pedal] = 0;

			if (elapsed < 800000UL) {
				/* Short press: TOGGLE (flip from original). */
				lr.r.transposition_extra_status = orig ? 0 : 1;
			} else {
				/* Long press: PUSH (restore to configured active state). */
				lr.r.transposition_extra_status = lr.r.transposition_extra_active;
			}
		}
	}
}

void layer_handle_pedal_input(struct layer_state & lr, int pedal, uint8_t val)
{
	return _layer_handle_pedal_input(lr, lr.r, pedal, val);
}

#if 1
void midi_handle_pedal_input(uint8_t pedal, uint8_t val)
{
	uint8_t i;

	if (pedal >= PEDALS)
		return;

	pedal_value[pedal] = val;

	if (gs.r.pedals[pedal].mode == PEDAL_MODE_NORMAL) {
		MU.sendControlChange(gs.r.pedals[pedal].cc, val, 1);
#ifdef MIDIBOX_HAVE_BT
		MB.sendControlChange(gs.r.pedals[pedal].cc, val, 1);
#endif
	}

	for (i = 0; i < LAYERS; i++) {
		struct layer_state & lr = ls[i];
		uint8_t prev_status = lr.r.status;

		layer_handle_pedal_input(lr, pedal, val);

		if (lr.r.status != prev_status) {
			midi_inform_lr_change(i, offsetof(struct layer_state_reg, status), 1);
		}
	}
}
#endif

void midi_update_layer_pedal(struct layer_state & lr, struct layer_state_reg & lr_from_r, struct midi_changes & changes, bool from)
{
	uint8_t cc, mode;
	uint8_t val;
	uint8_t i;
	bool set;
	bool ccc, pmc;

	for (i = 0; i < PEDALS; i++) {
		set = false;
		mode = lr_from_r.pedals[i].mode;
		cc = lr_from_r.pedals[i].cc;
		val = from ? 0 : pedal_value[i];

		ccc = (changes.pedal_cc & (1 << i)) ? true : false;
		pmc = (changes.pedal_mode & (1 << i)) ? true : false;

		if (mode == PEDAL_MODE_NORMAL) {
			if (
				(ccc || pmc) &&
				//(cc != PortamentoTime && cc != ExpressionController && cc != Pan && cc != ChannelVolume && cc != 71)
				(cc == Sustain || cc == Sostenuto || cc == SoftPedal || cc == Portamento)
			   ) {
					set = true;
			}
		} else if (
				mode == PEDAL_MODE_TOGGLE_ACT ||
				mode == PEDAL_MODE_PUSH_ACT ||
				mode == PEDAL_MODE_TOGGLE_TRANS_EXTRA ||
				mode == PEDAL_MODE_PUSH_TRANS_EXTRA ||
				mode == PEDAL_MODE_TOGGLE_PUSH_ACT ||
				mode == PEDAL_MODE_TOGGLE_PUSH_TRANS) {
			set = true;
		}

		if (set)
			_layer_handle_pedal_input(lr, lr_from_r, i, val);
	}
}

void midi_update_layer(struct layer_state & lr, struct layer_state_reg & lr_prev_r, struct midi_changes &changes)
{
	uint8_t i, j;
	static uint8_t s[32];
	uint8_t reslen = 0;

	if (changes.program || changes.all) {
		MS1.sendControlChange(BankSelect, lr.r.bs, lr.channel);
		MS1.sendControlChange(BankSelectLSB, lr.r.bs_lsb, lr.channel);
		MS1.sendProgramChange(lr.r.pgm, lr.channel);
	}

	if (lr_prev_r.release != lr.r.release || changes.all)
		MS1.sendControlChange(72, lr.r.release, lr.channel);

	if (lr_prev_r.attack != lr.r.attack || changes.all)
		MS1.sendControlChange(73, lr.r.attack, lr.channel);

	if (lr_prev_r.cutoff != lr.r.cutoff || changes.all)
		MS1.sendControlChange(74, lr.r.cutoff, lr.channel);

	if (lr_prev_r.decay != lr.r.decay || changes.all)
		MS1.sendControlChange(75, lr.r.decay, lr.channel);

	if (lr_prev_r.portamento_time != lr.r.portamento_time || changes.all)
		MS1.sendControlChange(5, lr.r.portamento_time, lr.channel);

	if ((changes.harmonic_bar_set || changes.program || changes.all) &&
			(lr.r.pgm == 16 && lr.r.bs == 32 && lr.r.bs_lsb == 68)) {
		i = roland_sysex_begin(s);
		s[i+0] = 0x40;
		s[i+1] = 0x40 | lr.part;
		s[i+2] = 0x51;

		s[i+3] = 0x00;
		s[i+4] = lr.r.percussion;

		for (j = 0; j < 9; j++) {
			s[i+5+j] = lr.r.harmonic_bar[j];
		}

		reslen = roland_sysex_finish(s, 3+2+9);
		MS1.sendSysEx(reslen, s, false);
	}

	if (changes.volume || changes.all) {
		i = roland_sysex_begin(s);
		s[i+0] = 0x40;
		s[i+1] = 0x10 | lr.part;
		s[i+2] = 0x19;
		s[i+3] = lr.r.volume;
		reslen = roland_sysex_finish(s, 3+1);
		MS1.sendSysEx(reslen, s, false);
	}

	midi_update_layer_pedal(lr, lr_prev_r, changes, true);
	if (changes.active)
		lr.r.active_status = lr.r.active;
	if (changes.transposition_extra_active)
		lr.r.transposition_extra_status = lr.r.transposition_extra_active;

	midi_update_layer_pedal(lr, lr.r, changes, false);

	if (lr.r.status != lr_prev_r.status) {
		midi_inform_lr_change(lr.index, offsetof(struct layer_state_reg, status), 1);
	}
}

void control_handle_midi_msg(int origin, const Message<128> & msg)
{
	if (gs.r.debug_s2u_all || ((origin || gs.r.debug_s2u)&& (msg.type == 0xF0 || msg.type == 0xf7))) {
		MU.send(msg);
	}

#ifdef MIDIBOX_HAVE_BT
	if (gs.r.debug_s2b_all || ((origin || gs.r.debug_s2b) && (msg.type == 0xF0 || msg.type == 0xf7))) {
		MB.send(msg);
	}
#endif
}

void midi_handle_controller_cmd(int origin, const uint8_t *c, uint16_t len)
{
	static Message<128> msg;
	static struct layer_state_reg lr_prev_r;
	static struct global_state gs_prev;
	/* Must be able to hold the whole register struct */
	static uint8_t _sysex[sizeof(struct layer_state_reg) > sizeof(struct global_state_reg) ?
			sizeof(struct layer_state_reg) : sizeof(struct global_state_reg)];

	uint8_t * s;
	uint8_t cmd;
	int i;
	uint8_t layer;
	uint8_t offset;
	uint8_t reqlen;
	uint8_t reslen = 0;
	uint8_t rescmd = 0;

	struct midi_changes changes = {0};

	if (len < 4)
		return;

	s = _sysex;

	cmd = (c[1] >> 4) & 0x07;
	layer = c[1] & 0x0F;
	offset = c[2];
	reqlen = c[3];

	len -= 4;
	c += 4;

	if (cmd == MIDIBOX_CMD_WRITE_REQ && layer == MIDIBOX_LAYER_ID_GLOBAL) {
		if (reqlen != len || offset + reqlen > sizeof(gs.r))
			return;

		gs_prev = gs;

		memcpy(((uint8_t*)(&gs.r)) + offset, c, reqlen);

		gs.tempo = (gs.r.tempo_msb << 7) + gs.r.tempo_lsb;

		if (gs.r.init) {
			gs.r.init = 0;
			changes.gs_enabled = 1;
			changes.gs_tempo = 1;
		}

		if (gs.r.enabled != gs_prev.r.enabled)
			changes.gs_enabled = 1;
		if (gs.tempo != gs_prev.tempo)
			changes.gs_tempo = 1;

		if (changes.gs_enabled)
			sendMidiLocalCTL(!gs.r.enabled);
		if (changes.gs_tempo)
			midi_change_tempo(gs.tempo);

	} else if (cmd == MIDIBOX_CMD_READ_REQ && layer == MIDIBOX_LAYER_ID_GLOBAL) {
		if (offset + reqlen > sizeof(gs.r))
			return;

		memcpy(s, ((uint8_t*)(&gs.r)) + offset, reqlen);
		reslen = reqlen;
		rescmd = MIDIBOX_CMD_READ_RES;
	} else if (cmd == MIDIBOX_CMD_WRITE_REQ && layer < LAYERS) {
		struct layer_state & lr = ls[layer];

		if (reqlen != len || offset + reqlen > sizeof(lr.r))
			return;

		lr_prev_r = ls[layer].r;

		memcpy(((uint8_t*)(&lr.r)) + offset, c, reqlen);

		reg2layer(lr);

		if (lr.r.init) {
			changes.all = 1;
		}

		/* R/O values */
		lr.r.init = 0;
		lr.r.active_status = lr_prev_r.active_status;
		lr.r.transposition_extra_status = lr_prev_r.transposition_extra_status;

		if (lr_prev_r.bs != lr.r.bs || lr_prev_r.bs_lsb != lr.r.bs_lsb || lr_prev_r.pgm != lr.r.pgm)
			changes.program = 1;

		if (lr_prev_r.volume != lr.r.volume)
			changes.volume = 1;

		if (lr_prev_r.percussion != lr.r.percussion)
			changes.harmonic_bar_set = 1;

		for (i = 0; i < 9; i++) {
			if (lr_prev_r.harmonic_bar[i] != lr.r.harmonic_bar[i]) {
				changes.harmonic_bar_set = 1;
			}
		}

#if 0
		if (lr_prev.part != lr.part) {
			changes.program = 1;
			changes.volume = 1;
			changes.part = 1;
		}
#endif

		if (lr_prev_r.active != lr.r.active)
			changes.active = 1;

		if (lr_prev_r.transposition_extra_active != lr.r.transposition_extra_active)
			changes.transposition_extra_active = 1;

		for (i = 0; i < PEDALS; i++) {
			if (lr_prev_r.pedals[i].cc != lr.r.pedals[i].cc) {
				changes.pedal_cc |= (1 << i);
			}
			if (lr_prev_r.pedals[i].mode != lr.r.pedals[i].mode) {
				changes.pedal_mode |= (1 << i);
			}
		}
		midi_update_layer(lr, lr_prev_r, changes);
	} else if (cmd == MIDIBOX_CMD_READ_REQ && layer < LAYERS) {
		struct layer_state & lr = ls[layer];

		if (offset + reqlen > sizeof(lr.r))
			return;

		memcpy(s, ((uint8_t*)(&lr.r)) + offset, reqlen);
		reslen = reqlen;
		rescmd = MIDIBOX_CMD_READ_RES;
	}

	if (reslen) {
		uint8_t *m = &(msg.sysexArray[1]);

		memcpy(m + 4, s, reslen);

		m[-1] = SystemExclusiveStart;
		m[0] = c[-4]; /* TODO: set correct destination */
		m[1] = ((rescmd & 0x07) << 4) | (layer & 0x0F);
		m[2] = offset;
		m[3] = reslen;

		reslen += 4;

		/* Add SysExStart and SysExEnd */

		for (i = 0; i < reslen; i++) {
			if (m[i] & 0x80) {
				//Serial.println(String("S1 ERR send pos: ") + i + " val" + m[i]);
				m[i] &= ~0x80;
			}
		}
		m[reslen] = SystemExclusiveEnd;

		msg.channel = 1;
		msg.type = SystemExclusive;
		msg.length = reslen + 2;
		msg.valid = true;
		msg.data1 = msg.length << 0;
		msg.data2 = msg.length << 8;

		thread_midi_msg_send_to_control(origin, msg);
	}
}

void handleUsbMidiMessage(const Message<128> & msg)
{
	int i;

	if (msg.type == SystemExclusive) {
		if (msg.sysexArray[1] == MIDIBOX_SYSEX_ID1 || msg.sysexArray[1] == MIDIBOX_SYSEX_ID2) {
			midi_handle_controller_cmd(1, msg.sysexArray + 1, msg.getSysExSize() - 2);
			keep_alive_received();
		} else if (msg.sysexArray[1] == MIDIBOX_PEDAL_SYSEX_ID) {
			midi_handle_pedal_input(msg.sysexArray[3], msg.sysexArray[4]);
			//keep_alive_received();
		} else {
			if (host_midi_allowed())
				MS1.send(msg);
		}
	} else {
		switch (msg.type)
		{
		case NoteOff:
		case NoteOn:
		case ControlChange:
		case PitchBend:
		case AfterTouchPoly:
		case AfterTouchChannel:
		case ProgramChange:
			if (host_midi_allowed())
				MS1.send(msg);
			break;
		default:
			break;
		}
	}
}

#ifdef MIDIBOX_HAVE_BT
void handleBleMidiMessage(const Message<128> & msg)
{
	int i;
	thread_control_msg_send_to_midi(2, msg);
}
#endif

void handleMidiMessage(int origin, const Message<128> & msg)
{
	if (msg.type == SystemExclusive) {
		if (msg.sysexArray[1] == MIDIBOX_SYSEX_ID1) {
			midi_handle_controller_cmd(origin, msg.sysexArray + 1, msg.getSysExSize() - 2);
		} else {
			MS1.send(msg);
		}
	} else {
		switch (msg.type)
		{
		case NoteOff:
		case NoteOn:
		case ControlChange:
		case PitchBend:
		case AfterTouchPoly:
		case AfterTouchChannel:
		case ProgramChange:
			MS1.send(msg);
			break;
		default:
			break;
		}
	}
}

void layer_handle_note_on_special(struct layer_state & lr, uint8_t lnote, uint8_t vol)
{
	uint16_t v;
	uint16_t ticks;

	lr.notes.ticks_remains[lnote] = 0;
	lr.last_note = lnote;
	lr.last_note_vol = vol;

	if (lr.r.mode & (NOTE_MODE_HOLD | NOTE_MODE_CUT)) {
		if (lr.r.mode == NOTE_MODE_HOLD1_4 || lr.r.mode == NOTE_MODE_CUT1_4) {
			ticks = 24;
		} else if (lr.r.mode == NOTE_MODE_HOLD1_2) {
			ticks = 48;
		} else if (lr.r.mode == NOTE_MODE_SHUFFLE) {
			ticks = 12;
		} else {
			ticks = 0;
		}
		lr.notes.ticks_remains[lnote] = ticks + (lr.note_length_mod * (ticks/2)) / 64;

		/* HOLD TO NEXT */
		for (int j = 0; j < 128; j++) {
			/* FIXME: Repeat already playing same note for NOTE_MODE_HOLD??? */
			if (/*lnote != j &&*/ layer_is_playing(lr, j)) {
				if (lnote != j) {
					layer_set_playing(lr, j, false, -1);
				}
				MS1.sendNoteOff(j, 0, lr.channel);
			}
		}
	}
}

void handleSMidiMessage(const midi::Message<128> & msg, uint8_t port)
{
	static midi::Message<128> msg_out;

	static unsigned char l;
	static unsigned char data;
	static unsigned char channel;
	static unsigned char cmd;
	static uint16_t vol;

	static unsigned char b1, b2;
	static unsigned char lnote;
	static unsigned char lchannel;
	static int8_t cc_int;

	static unsigned char lmask;
	static bool send, already_sent, note_in_bounds, lenabled, lactive;

	static struct {
		uint8_t pgm;
		uint8_t bsm;
		uint8_t bsl;
	} tc;

	struct midi_changes changes;
	changes = {0};

	if (msg.type == ActiveSensing) {
		if ((gs.r.status & GS_STATUS_INITED) == 0 && port == 0) {
			if (++gs.init_delay > 10) {
				midi_send_init();
			}
		}
		return;
	}

	if (msg.type == Clock)
		return;

	channel = msg.channel;
	cmd = msg.type;
	b1 = msg.data1;
	b2 = msg.data2;
	l = msg.length;

	//Serial.println(String("S1 MSG: ") + cmd + " len: " + l);

	thread_midi_msg_send_to_control(0, msg);

	/* FIXME: Disable input event processing when not inited.
	 * Piano sends on power-on program changes,
	 * last one is CH3: Bass+Cymbal, which results in
	 * configurig "selected_layer" (== 0) with this program
	 */
	if ((gs.r.status & GS_STATUS_INITED) == 0)
		return;

	for (l = 0; l < LAYERS; l++) {
		struct layer_state & lr = ls[l];
		lmask = 1 << l;
		lchannel = ((lr.channel_out_offset + l) & 0x0F) + 1;
		int8_t trans_extra_applied = lr.r.transposition_extra_status ? lr.transposition_extra : 0;
		lnote = (b1 + lr.transposition + trans_extra_applied) & 0x7F;
		lenabled = lr.r.enabled;
		lactive = lr.r.active_status;

		note_in_bounds = (b1 + lr.transposition + trans_extra_applied) == lnote ? 1 : 0;

		if (!(lr.channel_in_mask & (1 << (uint16_t) (channel-1))))
			continue;

		/* NoteOff must be passed even when midibox not enabled */
		if (cmd == midi::NoteOff || (cmd == midi::NoteOn && b2 == 0)) {
			/* Original note (before any transposition */
			if (true || lr.notes.note_origin[b1] & 0x80) {
				lnote = lr.notes.note_origin[b1] & 0x7F;
				note_in_bounds = 1;
			}

			layer_set_pressed(lr, lnote, false);
			if (note_in_bounds && layer_is_playing(lr, lnote)) {
				if (lr.r.mode & NOTE_MODE_HOLD && lr.notes.ticks_remains[lnote] != 0)
					continue;

				layer_set_playing(lr, lnote, false, b1);
				MS1.sendNoteOff(lnote, b2, lchannel);

				/* FIXME: better handling */
				lr.notes.ticks_remains[lnote] = 0;

				if (lr.r.mode == NOTE_MODE_SHUFFLE) {
					/* TODO: cancel next note on */
				}
			}
			continue;
		}

		if (!gs.r.enabled)
			continue;

		send = false;
		already_sent = false;

		if (!lenabled)
			continue;

		msg_out.type = msg.type;
		msg_out.channel = lchannel;
		msg_out.data1 = msg.data1;
		msg_out.data2 = msg.data2;
		msg_out.valid = msg.valid;
		msg_out.length = msg.length;

		if (cmd == midi::NoteOn) {
			if (lactive && note_in_bounds /*&& !layer_is_playing(lr, lnote)*/ && b1 >= lr.r.rangel && b1 <= lr.r.rangeu) {
				/* FIXME: Repeat already playing same note for NOTE_MODE_HOLD */
				layer_set_pressed(lr, lnote, true);
				layer_set_playing(lr, lnote, true, b1);
				layer_handle_note_on_special(lr, lnote, b2);

				vol = b2;
				vol *= lr.r.noteon_volume;
				MS1.sendNoteOn(lnote, vol / 127, lchannel);
			}
		} else if (cmd == midi::ProgramChange) {
			/* Send PC only to selected layer */
			if (l == gs.r.selected_layer) {
				/* Roland sends the PC after all CC:BankSelect */
				MS1.send(msg_out);
				tc.pgm = msg_out.data1;

				lr.r.pgm = tc.pgm;
				lr.r.bs = tc.bsm;
				lr.r.bs_lsb = tc.bsl;
				midi_inform_lr_change(l, offsetof(struct layer_state_reg, pgm), 3);
			}
		} else if (cmd == midi::ControlChange) {
			send = false;
			if (b1 == BankSelect || b1 == BankSelectLSB) {
				if (l == gs.r.selected_layer) {
					MS1.send(msg_out);
					if (b1 == BankSelect)
						tc.bsm = msg_out.data2;
					else
						tc.bsl = msg_out.data2;
				}
			} else if (b1 == ChannelVolume) {
				if (channel == lr.r.volume_ch) {
					lr.r.volume = b2;
					changes.volume = 1;
					midi_update_layer(lr, lr.r, changes);
					midi_inform_lr_change(l, offsetof(struct layer_state_reg, volume), 1);
					MS1.send(msg_out);
				}
			} else {
				send = true;
			}

			if (0) {
			} else if (b1 == midi::Sustain) {
				cc_int = CC_INT_SUSTAIN;
			} else if (b1 == midi::Sostenuto) {
				cc_int = CC_INT_SOSTENUTO;
			} else if (b1 == midi::SoftPedal) {
				cc_int = CC_INT_SOFT;
			} else {
				cc_int = -1;
			}

			if (cc_int >= 0) {
				lr.cc_val[cc_int] = b2;
				if (lr.r.cc_mode[cc_int] != PEDAL_MODE_NORMAL) {
					send = false;
				}
				if (lr.r.cc_mode[cc_int] == PEDAL_MODE_NOTELENGTH) {
					lr.note_length_mod = b2 - 64;
				}
			}
			if (send && !already_sent) {
				MS1.send(msg_out);
			}
		} else if (cmd == midi::SystemExclusive) {
			/* FIXME: modify sysex */
			if (l == gs.r.selected_layer) {
				/* INFO: copy sysex array if modified */
				MS1.send(msg);
			}
		} else {
			MS1.send(msg_out);
		}
	}
}

void handleS1MidiMessage(const midi::Message<128> & msg)
{
	handleSMidiMessage(msg, 0);
}

void handleS2MidiMessage(const midi::Message<128> & msg)
{
	uint8_t idx;
	unsigned long now;

	/* Debounce pedal buttons: filter only same-type events (on/on or off/off) */
	if (msg.data1 >= 36 && msg.data1 <= 60) {
		now = micros();
		idx = msg.data1 - 36;
		if (msg.type == NoteOn) {
			if (now - last_s2_note_on_time[idx] < 50000)
				return;
			last_s2_note_on_time[idx] = now;
		} else if (msg.type == NoteOff) {
			if (now - last_s2_note_off_time[idx] < 50000)
				return;
			last_s2_note_off_time[idx] = now;
		}
	}

	handleSMidiMessage(msg, 1);
}

void handleS1Error(int8_t e)
{
	if (e & (1 << ErrorActiveSensingTimeout) && (gs.r.status & GS_STATUS_INITED)) {
		gs.r.status &= ~GS_STATUS_INITED;
		midi_inform_lr_change(MIDIBOX_LAYER_ID_GLOBAL, offsetof(struct global_state_reg, status), 1);
	}
}

void handleS2Error(int8_t e)
{
}

void midi_init()
{
	uint8_t i;

	gs.r.config = 0;
	gs.r.status = 0;
	gs.r.init = 0;
	gs.r.selected_layer = 0;

	gs.init_delay = 0;
	gs.tempo = 120;
	gs.r.enabled = 1;

	gs2reg(gs);

	gs.r.debug_s2u_all = 1;
	gs.r.check_keep_alive = 0;

	gs.r.pedals[0].cc = Sustain;
	gs.r.pedals[1].cc = SoftPedal;
	gs.r.pedals[2].cc = Sostenuto;
#if 0
	gs.r.pedals[0].cc = GeneralPurposeController5;
	gs.r.pedals[1].cc = GeneralPurposeController6;
	gs.r.pedals[2].cc = GeneralPurposeController7;
	gs.r.pedals[3].cc = GeneralPurposeController8;
#endif

	gs.r.pedals[4].cc = GeneralPurposeController1;
	gs.r.pedals[5].cc = GeneralPurposeController2;
	gs.r.pedals[6].cc = GeneralPurposeController3;
	gs.r.pedals[7].cc = GeneralPurposeController4;

	for (i = 0; i < MIDIBOX_PEDALS; i++) {
		gs.r.pedals[i].mode = PEDAL_MODE_NORMAL;
		gs.r.pedals[i].min = 0x00;
		gs.r.pedals[i].max = 0x7f;
	}
	gs.r.pedals[3].mode = PEDAL_MODE_IGNORE;

	for (uint8_t l = 0; l < LAYERS; l++) {
		struct layer_state & lr = ls[l];
		lr.r.config = 0;
		lr.r.status = 0;

		lr.r.enabled = 0;
		lr.r.active = 1;
		lr.r.active_status = 1;
		lr.r.transposition_extra_active = 0;
		lr.r.transposition_extra_status = 0;
		lr.r.init = 0;
		lr.r.pgm = 0;
		lr.r.bs = 0;
		lr.r.bs_lsb = 68;
		lr.r.rangel = 0;
		lr.r.rangeu = 127;

		lr.r.volume = 127;
		lr.r.mode = 0;

		lr.index = l;
		lr.transposition = 0;
		lr.transposition_extra = 0;
		lr.channel_in_mask = 0xffff & (~0x10);
		lr.channel = l + 1;
		lr.channel_out_offset = 0;

		lr.r.release = 0x40;
		lr.r.attack = 0x40;
		lr.r.cutoff = 0x40;
		lr.r.decay = 0x40;

		lr.part = l + 1;
		layer2reg(lr);

		lr.r.pedals[0].cc = 0;
		lr.r.pedals[1].cc = 0;
		lr.r.pedals[2].cc = 0;
		lr.r.pedals[3].cc = 0;
		lr.r.pedals[4].cc = GeneralPurposeController1;
		lr.r.pedals[5].cc = GeneralPurposeController2;
		lr.r.pedals[6].cc = GeneralPurposeController3;
		lr.r.pedals[7].cc = GeneralPurposeController4;

		for (i = 0; i < MIDIBOX_PEDALS; i++)
			lr.r.pedals[i].mode = PEDAL_MODE_IGNORE;

		lr.r.percussion = 0;
		for (i = 0; i < 9; i++) {
			lr.r.harmonic_bar[i] = 0;
		}

		lr.r.portamento_time = 0;

		if (l < 2)
			lr.r.volume_ch = 1;
		else if (l >= 6)
			lr.r.volume_ch = 3;
		else
			lr.r.volume_ch = 0;

		lr.r.noteon_volume = 127;

		for (uint8_t j = 0; j < 128/8; j++) {
			lr.notes.note[j] = 0;
			lr.notes.note_pressed[j] = 0;
		}
		for (i = 0; i < CC_INT_COUNT; i++) {
			lr.cc_val[i] = 0;
			lr.r.cc_mode[i] = PEDAL_MODE_NORMAL;
		}
		lr.note_length_mod = 64;
	}

#if 0
	ls[0].transposition_extra = -12;
	ls[0].r.enabled = 1;
	ls[0].r.lo = 56;
	ls[1].r.hi = 55;
	ls[1].r.enabled = 1;
	ls[1].r.bs_lsb = 71;
	ls[1].r.bs = 0;
	ls[1].r.pgm = 33-1;
#else
	ls[0].transposition_extra = 0;
	ls[0].r.enabled = 1;

	ls[0].r.pedals[0].cc = Sustain;
	ls[0].r.pedals[1].cc = SoftPedal;
	ls[0].r.pedals[2].cc = Sostenuto;
/*
	ls[0].r.pedal_mode[0] = PEDAL_MODE_NORMAL;
	ls[0].r.pedal_mode[1] = PEDAL_MODE_NORMAL;
	ls[0].r.pedal_mode[2] = PEDAL_MODE_NORMAL;
*/
#endif

	ls[5].channel_in_mask = 0x10;
	ls[5].r.enabled = 1;
	ls[5].r.bs_lsb = 71;
	ls[5].r.bs = 0;
	ls[5].r.pgm = 33-1;
	ls[5].r.noteon_volume = 95;
	ls[5].r.mode = NOTE_MODE_HOLD1_4;

	layer2reg(ls[0]);
	layer2reg(ls[1]);
	layer2reg(ls[5]);

	next_tick = micros();

	MS1.begin(MIDI_CHANNEL_OMNI);
	MS1.turnThruOff();
	MS1.setHandleMessage(handleS1MidiMessage);
	MS1.setHandleError(handleS1Error);

#ifdef MIDIBOX_HAVE_PORT1
	MS2.begin(MIDI_CHANNEL_OMNI);
	MS2.turnThruOff();
	MS2.setHandleMessage(handleS2MidiMessage);
	MS2.setHandleError(handleS2Error);
#endif

	midi_piano_connect();
	//midi_send_init();
}

void smidi_init()
{
	MU.begin(MIDI_CHANNEL_OMNI);
	MU.turnThruOff();
	MU.setHandleMessage(handleUsbMidiMessage);

#ifdef MIDIBOX_HAVE_BT
	MB.begin(MIDI_CHANNEL_OMNI);
	MB.turnThruOff();
	MB.setHandleMessage(handleBleMidiMessage);
#endif
}

void midi_send_init()
{
	uint8_t i;

	/* Initialize default values */
	sendMidiLocalCTL(!gs.r.enabled);

	for (i = 0; i < LAYERS; i++) {
		struct layer_state & lr = ls[i];
		struct midi_changes changes = {0};

		changes.all = 1;
		midi_update_layer(lr, lr.r, changes);
	}

	gs.init_delay = 0;
	gs.r.status |= GS_STATUS_INITED;
	midi_inform_lr_change(MIDIBOX_LAYER_ID_GLOBAL, offsetof(struct global_state_reg, status), 1);
}

#if 1
void midi_handle_tc()
{
	uint8_t l, n;
	uint8_t lchannel;
	gs.mc.tc++;
	if (gs.mc.tc >= 24) {
		gs.mc.tc = 0;
		gs.mc.q++;
		if (gs.mc.q >= 4) {
			gs.mc.q = 0;
			gs.mc.b++;
		}
	}

	for (l = 0; l < LAYERS; l++) {
		struct layer_state & lr = ls[l];
		lchannel = ((lr.channel_out_offset + l) & 0x0F) + 1;
		if (
				lr.r.mode == NOTE_MODE_HOLDTONEXT ||
				lr.r.mode == NOTE_MODE_HOLD1_4 ||
				lr.r.mode == NOTE_MODE_HOLD1_2 ||
				lr.r.mode == NOTE_MODE_CUT1_4  ||
				lr.r.mode == NOTE_MODE_SHUFFLE) {
			for (n = 0; n < 128; n++) {
				if (layer_is_playing(lr, n)) {
					if (lr.notes.ticks_remains[n] > 0) {
						lr.notes.ticks_remains[n]--;
					}
					if (lr.notes.ticks_remains[n] == 0) {
						if (!layer_is_pressed(lr, n) || (lr.r.mode & NOTE_MODE_CUT)) {
							layer_set_playing(lr, n, false, -1);
							MS1.sendNoteOff(n, 0, lr.channel);
							if (lr.r.mode == NOTE_MODE_SHUFFLE && n == lr.last_note) {
							/* FIXME: check bounds */
								int16_t v = lr.note_length_mod;
								uint16_t vol = lr.last_note_vol;
								vol *= vol * 16 / 12;
								vol = vol > 127 ? 127 : vol;

//								lr.notes.ticks_remains[n+12] = v / 8;
								lr.notes.ticks_remains[n+12] = 20 - v * 15 / 127;
								layer_set_playing(lr, n+12, true, -1);
								MS1.sendNoteOn(n+12, lr.last_note_vol, lchannel);
							}
						}
					}
#if 0
					if (lr.notes.ticks_remains[n] == 0xFF) {
					} else if (lr.notes.ticks_remains[n] == 1) {
						layer_set_playing(lr, n, false);
						Serial1.write(midi::NoteOff | ((lr.channel_out_offset + l) & 0xF));
						Serial1.write(n);
						Serial1.write(0);

						lr.notes.ticks_remains[n]--;
					} else if (lr.notes.ticks_remains[n] != 0) {
						lr.notes.ticks_remains[n]--;
					}
#endif
				}
			}
		}
	}
}
#endif

#if 0
void midi_handle_instrument_cmd(uint8_t cmd, uint8_t b1, uint8_t b2)
{
	uint8_t ch = (cmd & 0x0F) + 1;
	cmd &= 0xF0;

	if (cmd == midi::NoteOff) {
		USBMIDI.sendNoteOff(b1, b2, ch);
	} else if (cmd == midi::NoteOn) {
		USBMIDI.sendNoteOn(b1, b2, ch);
	} else if (cmd == midi::ProgramChange) {
		USBMIDI.sendProgramChange(b1, ch);
	} else if (cmd == midi::ProgramChange) {
		USBMIDI.sendControlChange(b1, b2, ch);
	}
}

void midi_loop()
{
	static char in_sysex = 0;

	static unsigned char l;
	static unsigned char data;
	static unsigned char channel;
	static unsigned char cmd;

	static unsigned char b1, b2;
	static unsigned char lnote;
	static unsigned char lchannel;

	static unsigned char lmask;
	static bool send, finalize_sent, note_in_bounds;

#ifdef MIDI_TC_INTERNAL
	static unsigned long us;

	us = micros();
	if (us > next_tick) {
		next_tick = us + 1000000 / (tempo * 24 / 60);
		midi_handle_tc();
	}
#endif

	//midi_handle_config();

	while (Serial1.available()) {
		data = Serial1.read();
		cmd = (data & 0xF0);
#if 0
		if (1/*cmd != 240 */) {
			Serial.print("MIDI cmd: "); Serial.print(cmd);
//			Serial.print(" data "); Serial.print(data);
			Serial.println("");
		}

		continue;
#endif

		/* Not status byte? Not in sync */
		if ((data & 0x80) == 0) {
			if (in_sysex == 1) {
				/* Store SysEx */
				if (sysex_len < sizeof(sysex_data)) {
					sysex_data[sysex_len] = data;
					sysex_len++;
				} else {
					/* Max size overflowed */
					in_sysex = 0;
				}
			} else {
				/* Error in SysEx */
				in_sysex = 0;
			}
			continue;
		}

		/* System Common Messages */
		if (cmd == 0xF0) {
			if (data == midi::SystemExclusiveStart) {
				in_sysex = 1;
				sysex_len = 0;
			} else if (data == midi::SystemExclusiveEnd) {
				in_sysex = 0;
				midi_handle_sysex();
			} else if (data == midi::TimeCodeQuarterFrame) {
				while (Serial1.available() == 0);
				b1 = Serial1.read();
			} else if (data == midi::SongPosition) {
				while (Serial1.available() == 0);
				b1 = Serial1.read();
				while (Serial1.available() == 0);
				b2 = Serial1.read();
			} else if (data == midi::SongSelect) {
				while (Serial1.available() == 0);
				b1 = Serial1.read();
			} else if (data >= midi::Clock && data < midi::SystemReset) {
				if (data == midi::Clock) {
#ifndef MIDI_TC_INTERNAL
					midi_handle_tc();
#endif
				}
			}
			continue;
		}

		channel = data & 0x0F;

		while (Serial1.available() == 0);
		b1 = Serial1.read();

		if (cmd != midi::ProgramChange && cmd != midi::AfterTouchChannel) {
			while (Serial1.available() == 0);
			b2 = Serial1.read();
		}
		midi_handle_instrument_cmd(cmd, b1, b2);
		//DEBUG_PRINT_MIDI_CMD

		for (l = 0; l < LAYERS; l++) {
			struct layer_state & lr = ls[l];
			lmask = 1 << l;
			lchannel = (lr.channel_out_offset + l) & 0xF;
			lnote = (b1 + lr.transposition) & 0x7F;

			note_in_bounds = (b1 + lr.transposition) == lnote ? 1 : 0;
			//DEBUG_PRINT_LR_STATE

			if (cmd == midi::NoteOff) {
				/* Original note (before any transposition */
				if (true || lr.notes.note_origin[b1] & 0x80) {
					lnote = lr.notes.note_origin[b1] & 0x7F;
					note_in_bounds = 1;
				}

				if (note_in_bounds && layer_is_playing(lr, lnote)) {
					if (lr.mode & NOTE_MODE_HOLD && lr.notes.ticks_remains[lnote] != 0)
						continue;

					layer_set_playing(lr, lnote, false, b1);
					Serial1.write(cmd | lchannel);
					Serial1.write(lnote);
					Serial1.write(b2);

					/* FIXME: better handling */
					lr.notes.ticks_remains[lnote] = 0;

					if (lr.mode == NOTE_MODE_SHUFFLE) {
						/* TODO: cancel next note on */
					}
				}
				continue;
			}

			if (!gs.enabled)
				continue;

			send = false;
			finalize_sent = false;
			if (cmd == midi::ControlChange) {
				if (b1 == midi::Sustain && lr.cc_damper) {
					lr.cc_damper = b2;
					send = true;
					finalize_sent = true;
				}

				if (
					(b1 == midi::Sostenuto && lr.cc_pedal2_mode == PEDAL_MODE_TOGGLE_ACT) ||
					(b1 == midi::SoftPedal && lr.cc_pedal3_mode == PEDAL_MODE_TOGGLE_ACT)
				) {
					if (b2 == 0) {
						lr.enabled = lr.status;
					} else if (b2 == 0x7F) {
						lr.enabled = !lr.status;
					}
				}

				if (send) {
					Serial1.write(cmd | lchannel);
					Serial1.write(b1);
					Serial1.write(b2);
				}
			}

			if (!(lr.enabled) || !(lr.channel_in_mask & (1 << (uint16_t) channel)))
				continue;

			if (cmd == midi::NoteOn) {
				if (note_in_bounds /*&& !layer_is_playing(lr, lnote)*/ && b1 >= lr.lo && b1 <= lr.hi) {
					/* FIXME: Repeat already playing same note for NOTE_MODE_HOLD */
					layer_set_playing(lr, lnote, true, b1);
					lr.notes.ticks_remains[lnote] = 0;
					lr.last_note = lnote;
					lr.last_note_vol = b2;

					if (lr.cc_pedal3_mode == PEDAL_MODE_NOTELENGTH) {
						if (true || lr.cc_expression < 127) {
							uint16_t v = lr.cc_expression;
							if (lr.mode == NOTE_MODE_HOLD1_4 || lr.mode == NOTE_MODE_CUT1_4) {
							    lr.notes.ticks_remains[lnote] = v / 4;
							} else if (lr.mode == NOTE_MODE_HOLD1_2) {
							    lr.notes.ticks_remains[lnote] = v / 2;
							} else if (lr.mode == NOTE_MODE_SHUFFLE) {
							    lr.notes.ticks_remains[lnote] = v / 8;
							    lr.notes.ticks_remains[lnote] = 4 + v * 15 / 127;
							}

							/* HOLD TO NEXT */
							for (int j = 0; j < 128; j++) {
								/* FIXME: Repeat already playing same note for NOTE_MODE_HOLD??? */
								if (/*lnote != j &&*/ layer_is_playing(lr, j)) {
									if (lnote != j) {
										layer_set_playing(lr, j, false, -1);
									}
									Serial1.write(cmd | lchannel);
									Serial1.write(j);
									Serial1.write((unsigned char)0);
								}
							}
						}
					}

					uint16_t vol = b2;
					vol *= lr.volume;
					Serial1.write(cmd | lchannel);
					Serial1.write(lnote);
					Serial1.write(vol / 100);
				}
#if 0
			} else if (cmd == midi::NoteOff) {
				/* Already handled */
				if (note_in_bounds && layer_note[lnote] & lmask) {
					layer_note[lnote] &= ~lmask;
					Serial1.write(cmd | lchannel);
					Serial1.write(lnote);
					Serial1.write(b2);
				}
#endif
			} else if (cmd == midi::ProgramChange || cmd == midi::AfterTouchChannel) {
				Serial1.write(cmd | lchannel);
				Serial1.write(b1);
			} else if (cmd == midi::ControlChange) {
				send = true;
				if (b1 == midi::Sustain) {
					lr.cc_damper = b2;

					if (lr.cc_pedal1_mode != PEDAL_MODE_NORMAL)
						send = false;
				} else if ((b1 == midi::SoftPedal && lr.cc_pedal3_mode == PEDAL_MODE_NOTELENGTH) ||
				           (b1 == midi::Sostenuto && lr.cc_pedal2_mode == PEDAL_MODE_NOTELENGTH)) {
					lr.cc_expression = b2;

//					if (lr.cc_pedal3_mode != PEDAL_MODE_NORMAL)
						send = false;
				} else if (b1 == midi::Sostenuto) {
					if (lr.cc_pedal2_mode != PEDAL_MODE_NORMAL)
						send = false;
				}
				if (send && !finalize_sent) {
					Serial1.write(cmd | lchannel);
					Serial1.write(b1);
					Serial1.write(b2);
				}
			} else if (cmd == midi::AfterTouchPoly || cmd == midi::PitchBend) {
				Serial1.write(cmd | lchannel);
				Serial1.write(b1);
				Serial1.write(b2);
			}
		}
	}
}
#endif
