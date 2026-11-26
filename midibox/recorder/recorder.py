import time
import threading
import mido
from pathlib import Path
from typing import Optional
from mido import Message, MidiFile, MidiTrack


DEFAULT_TEMPO = 500000
DEFAULT_TICKS_PER_BEAT = 480

BACKUP_INTERVAL = 60 * 5
BACKUP_CHECK_PERIOD = 5


class Recorder():
    def __init__(self, port: str):
        self._port_name = port
        self._midifile = None

        self.track = MidiTrack()
        self.mid = MidiFile(ticks_per_beat=DEFAULT_TICKS_PER_BEAT)
        self.mid.tracks.append(self.track)
        self.filepath: Optional[Path] = None
        self.last_save: Optional[float] = None
        self.last_event = 0.0

        self._lock = threading.Lock()
        self._stop_event = threading.Event()
        self.init()

        self._backup_thread = threading.Thread(target=self._backup_loop, daemon=True)
        self._backup_thread.start()

    def init(self) -> None:
        self.portin = mido.open_input(self._port_name)
        self.portin.callback = self._input_callback

    def _backup_loop(self) -> None:
        while not self._stop_event.wait(BACKUP_CHECK_PERIOD):
            self._maybe_save(time.time())

    def _maybe_save(self, ts: float, force: bool = False) -> None:
        with self._lock:
            if self.last_save is None or self.filepath is None:
                return
            if force or (self.last_save < self.last_event and self.last_save + BACKUP_INTERVAL < ts):
                self.last_save = self.last_event
                self.mid.save(self.filepath)

    def _input_callback(self, msg: Message) -> None:
        ts = time.time()
        if msg.type in ['note_on', 'note_off', 'control_change']:
            with self._lock:
                if self.last_save is None:
                    self.last_event = ts
                    self.last_save = ts
                    self.filepath = Path(f"~/midibox_rec_{int(ts)}.mid").expanduser()

                rts = ts - self.last_event
                tst = mido.second2tick(rts, DEFAULT_TICKS_PER_BEAT, DEFAULT_TEMPO)
                m2 = msg.copy(time=tst)
                self.track.append(m2)
                self.last_event = ts

        self._maybe_save(ts)

    def close(self):
        self._stop_event.set()
        self._maybe_save(time.time(), force=True)
