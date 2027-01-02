/* Arduino core */
//#include <Stream.h>
//#include <String.h>

#include <string>
#include <vector>

//#include <rtmidi/RtMidi.h>

#ifndef __VIRTUALSERIAL_H__
#define __VIRTUALSERIAL_H__

unsigned long micros();

class VirtualSerial//: public Stream
{
public:
	VirtualSerial() {}
	virtual ~VirtualSerial() {}

	void begin(int speed) {}
	virtual int available() {return 0;}
	virtual int read() {return 0;}
	virtual int peek() {return 0;}
	virtual size_t write(uint8_t) {return 0;}
};

class TUHMidiSerial: public VirtualSerial
{
	std::vector<uint8_t> m_input_message;
	uint8_t m_buf[256];

	/* Ring buffer for data which wait for the USB stack */
	static const size_t TX_QUEUE_SIZE = 4096;
	/* A new message is accepted only with this space left. Must be
	 * greater than the longest message (SysEx), so it always fits whole */
	static const size_t TX_QUEUE_RESERVE = 256;
	uint8_t m_tx_queue[TX_QUEUE_SIZE];
	size_t m_tx_head;
	size_t m_tx_count;
	bool m_tx_drop; /* Dropping rest of the current message */
	bool m_tx_overflow; /* Some message was dropped since the piano connected */
public:
	TUHMidiSerial(): m_tx_head(0), m_tx_count(0), m_tx_drop(false), m_tx_overflow(false) {
		m_input_message.reserve(256);
	}
	virtual ~TUHMidiSerial() {}

	void begin(int speed) {}

	virtual int available();
	virtual int read();
	virtual int peek() {return 0;}
	virtual size_t write(uint8_t);

	void rx_cb(uint8_t);
	void tx_task();
	bool tx_overflow() const {return m_tx_overflow;}
};

class UartMidiSerial: public VirtualSerial
{
	int m_buf;
public:
	UartMidiSerial() {m_buf = -1;};
	virtual ~UartMidiSerial() {};

	void begin(int speed);

	virtual int available();
	virtual int read();
	virtual int peek() {return 0;}
	virtual size_t write(uint8_t);
};

class StdoutSerial: public VirtualSerial
{
public:
	StdoutSerial() {}
	virtual ~StdoutSerial() {};

	virtual size_t write(uint8_t c) {fprintf(stdout, "%c", c); fflush(stdout); return 1;}
};

extern StdoutSerial Serial;
#endif
