//go:build linux || darwin || windows

package ipc

import (
	"encoding/binary"
	"io"
	"net"
	"time"
)

const (
	streamFrameSize = 64 << 10
	streamLinger    = 30 * time.Second
)

// Stream carries the bulk data of one RPC to Throne over a socket of its own, so neither side has to hold all of it.
// Little-endian, core to Throne only: [token], then [uint32 len][data] frames, then [uint32 0][uint32 len][error], empty on success.
// Throne closes its end when it has read the last frame, or earlier to cancel.
type Stream struct {
	conn net.Conn
	// Sent with the first frame: Qt's pipes have no buffer, so a write waits for Throne, which reads only after the RPC's answer.
	token    []byte
	frame    [4 + streamFrameSize]byte
	peerGone chan struct{}
}

func OpenStream(socketName string, token []byte, expectedPid int) (*Stream, error) {
	conn, err := Dial(socketName, expectedPid)
	if err != nil {
		return nil, err
	}
	s := &Stream{conn: conn, token: token, peerGone: make(chan struct{})}
	go func() {
		defer close(s.peerGone)
		_, _ = io.Copy(io.Discard, conn)
	}()
	return s, nil
}

// PeerGone is closed when Throne has closed its end.
func (s *Stream) PeerGone() <-chan struct{} {
	return s.peerGone
}

func (s *Stream) send(frame []byte) error {
	if s.token != nil {
		if _, err := s.conn.Write(s.token); err != nil {
			return err
		}
		s.token = nil
	}
	_, err := s.conn.Write(frame)
	return err
}

// Write blocks until Throne reads, so an RPC must answer first.
func (s *Stream) Write(p []byte) (int, error) {
	written := 0
	for len(p) > 0 {
		n := copy(s.frame[4:], p)
		binary.LittleEndian.PutUint32(s.frame[:], uint32(n))
		if err := s.send(s.frame[:4+n]); err != nil {
			return written, err
		}
		written += n
		p = p[n:]
	}
	return written, nil
}

// Finish reports how the data ended, nil for complete, and closes the stream once Throne has read it all.
func (s *Stream) Finish(err error) {
	message := ""
	if err != nil {
		message = err.Error()
	}
	n := copy(s.frame[8:], message)
	binary.LittleEndian.PutUint32(s.frame[0:], 0)
	binary.LittleEndian.PutUint32(s.frame[4:], uint32(n))
	if err := s.send(s.frame[:8+n]); err == nil {
		select {
		case <-s.peerGone:
		case <-time.After(streamLinger):
		}
	}
	s.conn.Close()
}

// Close drops the stream without an ending.
func (s *Stream) Close() {
	s.conn.Close()
}
